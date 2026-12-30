#import <AVFoundation/AVFoundation.h>
#import <AudioToolbox/AudioToolbox.h>
#include "mac.h"
#include "video.h"
#include <QPointer>
#include <atomic>

namespace {
AudioStreamBasicDescription format(bool output)
{
    const UInt32 channels = output ? 2 : 1, bytes = output ? 4 : 2;
    return {48000, kAudioFormatLinearPCM,
            (output ? kAudioFormatFlagIsFloat : kAudioFormatFlagIsSignedInteger) | kAudioFormatFlagIsPacked,
            channels * bytes, 1, channels * bytes, channels, bytes * 8, 0};
}

class MacSpeakers final : public AudioOutput
{
public:
    ~MacSpeakers() override { if (m_queue) AudioQueueDispose(m_queue, true); }
    void play(const QByteArray &pcm) override
    {
        m_buffer.push(pcm);
        if (!m_queue && !m_error) m_error = !open();
    }
    bool open()
    {
        const auto f = format(true);
        if (AudioQueueNewOutput(&f, render, this, nullptr, nullptr, 0, &m_queue)) return false;
        for (int i = 0; i < 3; ++i) {
            AudioQueueBufferRef b;
            if (AudioQueueAllocateBuffer(m_queue, 480 * f.mBytesPerFrame, &b)) return false;
            render(this, m_queue, b);
        }
        return AudioQueueStart(m_queue, nullptr) == noErr;
    }
private:
    static void render(void *p, AudioQueueRef queue, AudioQueueBufferRef b)
    {
        static_cast<MacSpeakers *>(p)->m_buffer.pop(static_cast<float *>(b->mAudioData), 480);
        b->mAudioDataByteSize = 480 * 2 * sizeof(float);
        AudioQueueEnqueueBuffer(queue, b, 0, nullptr);
    }
    AudioJitterBuffer m_buffer;
    AudioQueueRef m_queue = nullptr;
    bool m_error = false;
};

class MacMicrophone final : public AudioInput
{
public:
    ~MacMicrophone() override { setOpen(false); }
    void setOpen(bool on) override
    {
        if (std::exchange(m_requested, on) == on) return;
        if (!on) {
            if (m_queue) AudioQueueDispose(m_queue, true);
            m_queue = nullptr;
            return;
        }
        QPointer<MacMicrophone> guard(this);
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL ok) {
            dispatch_async(dispatch_get_main_queue(), ^{
                if (!guard || !guard->m_requested || guard->m_queue) return;
                if (!ok || !guard->start()) {
                    guard->setOpen(false);
                    Q_EMIT guard->openFailed();
                }
            });
        }];
    }
private:
    bool start()
    {
        const auto f = format(false);
        if (AudioQueueNewInput(&f, receive, this, nullptr, nullptr, 0, &m_queue)) return false;
        for (int i = 0; i < 3; ++i) {
            AudioQueueBufferRef b;
            if (AudioQueueAllocateBuffer(m_queue, 480 * f.mBytesPerFrame, &b) ||
                AudioQueueEnqueueBuffer(m_queue, b, 0, nullptr)) return false;
        }
        return AudioQueueStart(m_queue, nullptr) == noErr;
    }
    static void receive(void *p, AudioQueueRef queue, AudioQueueBufferRef b, const AudioTimeStamp *,
                        UInt32, const AudioStreamPacketDescription *)
    {
        if (b->mAudioDataByteSize)
            Q_EMIT static_cast<MacMicrophone *>(p)->chunk(QByteArray(static_cast<const char *>(b->mAudioData), b->mAudioDataByteSize));
        AudioQueueEnqueueBuffer(queue, b, 0, nullptr);
    }
    AudioQueueRef m_queue = nullptr;
    bool m_requested = false;
};

NSArray<AVCaptureDevice *> *cameras()
{
    return [AVCaptureDeviceDiscoverySession discoverySessionWithDeviceTypes:
        @[AVCaptureDeviceTypeBuiltInWideAngleCamera, AVCaptureDeviceTypeExternal, AVCaptureDeviceTypeContinuityCamera]
        mediaType:AVMediaTypeVideo position:AVCaptureDevicePositionUnspecified].devices;
}
NSString *cameraError(NSError *error)
{
    if ([error.domain isEqualToString:AVFoundationErrorDomain]) {
        switch (error.code) {
        case AVErrorDeviceWasDisconnected:
        case AVErrorDeviceNotConnected:
            return @"NotFoundError";
        case AVErrorApplicationIsNotAuthorized:
        case AVErrorApplicationIsNotAuthorizedToUseDevice:
        case AVErrorContentIsNotAuthorized:
            return @"NotAllowedError";
        default:
            break;
        }
    }
    return @"NotReadableError";
}
}

@interface PontellaCamera : NSObject <AVCaptureVideoDataOutputSampleBufferDelegate> {
@public
    std::atomic_bool keyframe;
    std::unique_ptr<Mac::VideoEncoder> encoder;
}
@property(copy) void (^frame)(bool, QByteArray);
@property(copy) void (^status)(NSString *error);
@property(strong) AVCaptureSession *session;
@property(strong) AVCaptureVideoDataOutput *output;
@property(strong) dispatch_queue_t queue;
- (void)start:(NSString *)name;
- (void)stop;
@end

@implementation PontellaCamera
- (void)start:(NSString *)name
{
    self.queue = dispatch_queue_create("Pontella.camera", DISPATCH_QUEUE_SERIAL);
    keyframe = true;
    dispatch_async(self.queue, ^{
        AVCaptureDevice *d = nil;
        if (!name.length) d = [AVCaptureDevice defaultDeviceWithMediaType:AVMediaTypeVideo];
        else for (AVCaptureDevice *c in cameras()) if ([c.uniqueID isEqualToString:name]) { d = c; break; }
        if (!d) { self.status(@"NotFoundError"); return; }
        NSError *deviceError = nil;
        AVCaptureDeviceInput *input = [AVCaptureDeviceInput deviceInputWithDevice:d error:&deviceError];
        AVCaptureSession *s = [AVCaptureSession new];
        if (!input || ![s canAddInput:input]) { self.status(input ? @"NotReadableError" : cameraError(deviceError)); return; }
        [s addInput:input];
        if ([s canSetSessionPreset:AVCaptureSessionPreset1280x720]) s.sessionPreset = AVCaptureSessionPreset1280x720;
        self.output = [AVCaptureVideoDataOutput new];
        self.output.alwaysDiscardsLateVideoFrames = YES;
        self.output.videoSettings = @{(NSString *)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)};
        if (![s canAddOutput:self.output]) { self.status(@"NotReadableError"); return; }
        [s addOutput:self.output];
        [self.output setSampleBufferDelegate:self queue:self.queue];
        self.session = s;
        self->encoder = std::make_unique<Mac::VideoEncoder>(true);
        [s startRunning];
        self.status(s.running ? nil : @"NotReadableError");
    });
}
- (void)stop
{
    dispatch_async(self.queue, ^{
        [self.output setSampleBufferDelegate:nil queue:nullptr];
        [self.session stopRunning];
        self.output = nil;
        self.session = nil;
        self->encoder.reset();
    });
}
- (void)captureOutput:(AVCaptureOutput *)output didOutputSampleBuffer:(CMSampleBufferRef)b fromConnection:(AVCaptureConnection *)connection
{
    if (!encoder || !CMSampleBufferDataIsReady(b)) return;
    bool error = false;
    const bool key = keyframe.exchange(false);
    auto t = encoder->encode(CMSampleBufferGetImageBuffer(b), key, &error);
    if (error) self.status(@"NotReadableError");
    else if (!t.data.isEmpty()) self.frame(t.keyframe, std::move(t.data));
    else if (key) keyframe = true; // skipped requested keyframe: ask again on the next captured frame
}
@end

namespace {
class MacCamera final : public Camera
{
public:
    explicit MacCamera(QString id) : m_id(std::move(id)) {}
    ~MacCamera() override { setActive(false); }
    void setActive(bool on) override
    {
        if (!on) {
            m_lifetime.reset();
            [m_camera stop];
            m_camera = nil;
            return;
        }
        if (m_lifetime) return;
        m_lifetime = std::make_shared<int>(0);
        std::weak_ptr lifetime(m_lifetime);
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeVideo completionHandler:^(BOOL ok) {
            dispatch_async(dispatch_get_main_queue(), ^{
                if (lifetime.expired()) return;
                if (!ok) { fail(@"NotAllowedError"); return; }
                m_camera = [PontellaCamera new];
                m_camera.status = ^(NSString *error) {
                    dispatch_async(dispatch_get_main_queue(), ^{
                        if (lifetime.expired()) return;
                        if (error) fail(error); else reportControls(true);
                    });
                };
                m_camera.frame = ^(bool keyframe, QByteArray d) {
                    dispatch_async(dispatch_get_main_queue(), ^{
                        if (!lifetime.expired()) Q_EMIT frame(keyframe, d);
                    });
                };
                [m_camera start:m_id.toNSString()];
            });
        }];
    }
    void requestKeyframe() override { if (m_camera) m_camera->keyframe = true; }
    void applyControls(const QJsonObject &) override { if (m_camera) reportControls(false); }
private:
    void reportControls(bool fresh)
    {
        Q_EMIT report({{"nueva", fresh}, {"capacidades", QJsonObject{}}, {"valores", QJsonObject{}}, {"fabrica", QJsonObject{}}});
    }
    void fail(NSString *code = @"NotReadableError")
    {
        setActive(false);
        Q_EMIT report({{"error", QString::fromNSString(code)}});
    }
    QString m_id;
    std::shared_ptr<int> m_lifetime;
    PontellaCamera *m_camera = nil;
};
}

QList<Camera::Info> Camera::list()
{
    QList<Info> l;
    for (AVCaptureDevice *d in cameras()) l << Info{QString::fromNSString(d.uniqueID), QString::fromNSString(d.localizedName)};
    return l;
}
std::unique_ptr<AudioOutput> AudioOutput::create() { return std::make_unique<MacSpeakers>(); }
std::unique_ptr<AudioInput> AudioInput::create() { return std::make_unique<MacMicrophone>(); }
std::unique_ptr<Camera> Camera::create(const QString &id) { return std::make_unique<MacCamera>(id); }
std::unique_ptr<VirtualAudio> VirtualAudio::create(const QString &) { return {}; }
