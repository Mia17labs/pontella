#import <Foundation/Foundation.h>
#include "video.h"
#include <QtEndian>
#include <cmath>

namespace {
// Convert AVCC to Annex B, including SPS and PPS on each keyframe.
Encoder::Packet annexB(CMSampleBufferRef sample)
{
    auto *format = CMSampleBufferGetFormatDescription(sample);
    auto *b = CMSampleBufferGetDataBuffer(sample);
    if (!format || !b) return {};
    CFArrayRef data = CMSampleBufferGetSampleAttachmentsArray(sample, false);
    const bool keyframe = !data || !CFArrayGetCount(data) ||
        !CFDictionaryContainsKey((CFDictionaryRef)CFArrayGetValueAtIndex(data, 0), kCMSampleAttachmentKey_NotSync);
    size_t count = 0;
    int length = 0;
    if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(format, 0, nullptr, nullptr, &count, &length) || length != 4) return {};
    QByteArray d;
    if (keyframe) {
        for (size_t i = 0; i < count; ++i) {
            const uint8_t *p;
            size_t n;
            if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(format, i, &p, &n, nullptr, nullptr)) return {};
            d.append("\0\0\0\1", 4).append(reinterpret_cast<const char *>(p), qsizetype(n));
        }
    }
    const size_t n = CMBlockBufferGetDataLength(b);
    if (!n || n >= (8 << 20) - size_t(d.size()) - 1) return {};
    qsizetype pos = d.size();
    d.resize(pos + qsizetype(n));
    if (CMBlockBufferCopyDataBytes(b, 0, n, d.data() + pos)) return {};
    while (pos < d.size()) {
        if (d.size() - pos < 4) return {};
        const auto size = qFromBigEndian<quint32>(d.constData() + pos);
        if (!size || size > d.size() - pos - 4) return {};
        qToBigEndian<quint32>(1, d.data() + pos);
        pos += 4 + qsizetype(size);
    }
    return {keyframe, std::move(d)};
}
}

Mac::VideoEncoder::~VideoEncoder() { close(); }

void Mac::VideoEncoder::close()
{
    if (m_vt) {
        VTCompressionSessionInvalidate(m_vt);
        CFRelease(m_vt);
        m_vt = nullptr;
    }
    m_cpu.reset();
    m_n = 0;
    m_skips = 0;
}

void Mac::VideoEncoder::prepare(int w, int h)
{
    close();
    m_w = w;
    m_h = h;
    const int fps = m_camera ? 30 : 60;
    const int bits = m_camera ? 5000000 : std::clamp(w * h * 9, 4000000, 60000000);
    if (m_hardware) {
        NSDictionary *spec = @{(__bridge NSString *)kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder: @YES};
        if (!VTCompressionSessionCreate(nullptr, w, h, kCMVideoCodecType_H264, (__bridge CFDictionaryRef)spec,
                                       nullptr, nullptr, nullptr, nullptr, &m_vt)) {
            NSDictionary *settings = @{
                (__bridge NSString *)kVTCompressionPropertyKey_RealTime: @YES,
                (__bridge NSString *)kVTCompressionPropertyKey_AllowFrameReordering: @NO,
                (__bridge NSString *)kVTCompressionPropertyKey_AverageBitRate: @(bits),
                (__bridge NSString *)kVTCompressionPropertyKey_ExpectedFrameRate: @(fps),
                (__bridge NSString *)kVTCompressionPropertyKey_MaxKeyFrameInterval: @(fps * 4),
                (__bridge NSString *)kVTCompressionPropertyKey_ProfileLevel: (__bridge NSString *)kVTProfileLevel_H264_High_AutoLevel
            };
            if (!VTSessionSetProperties(m_vt, (__bridge CFDictionaryRef)settings) &&
                !VTCompressionSessionPrepareToEncodeFrames(m_vt)) return;
            close();
        }
    }
    m_cpu = m_camera ? std::make_unique<Encoder>(w, h, fps, bits)
                     : std::make_unique<Encoder>(w, h, Encoder::Screen{});
}

Encoder::Packet Mac::VideoEncoder::encode(CVPixelBufferRef image, bool keyframe, bool *error)
{
    if (error) *error = false;
    if (!image || CVPixelBufferGetPixelFormatType(image) != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange ||
        CVPixelBufferGetPlaneCount(image) != 2) {
        if (error) *error = true;
        return {};
    }
    const int w = int(CVPixelBufferGetWidth(image)), h = int(CVPixelBufferGetHeight(image));
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192 || (w | h) & 1) {
        if (error) *error = true;
        return {};
    }
    if (w != m_w || h != m_h) prepare(w, h);
    keyframe = keyframe || !m_n;
    if (m_vt) {
        NSDictionary *prop = keyframe ? @{(__bridge NSString *)kVTEncodeFrameOptionKey_ForceKeyFrame: @YES} : nil;
        const auto pts = CMTimeMake(m_n++, m_camera ? 30 : 60);
        __block OSStatus callbackStatus = noErr;
        __block bool gotSample = false;
        __block Encoder::Packet packet{};
        OSStatus e = VTCompressionSessionEncodeFrameWithOutputHandler(m_vt, image, pts, kCMTimeInvalid,
            (__bridge CFDictionaryRef)prop, nullptr, ^(OSStatus status, VTEncodeInfoFlags, CMSampleBufferRef b) {
                if (status != noErr) { callbackStatus = status; return; }
                if (!b) return;
                gotSample = true;
                packet = annexB(b);
            });
        if (!e) e = VTCompressionSessionCompleteFrames(m_vt, pts);
        const bool bad = callbackStatus != noErr || (gotSample && (packet.data.isEmpty() || (keyframe && !packet.keyframe)));
        if (!e && !bad) {
            if (gotSample) {
                m_skips = 0;
                return packet;
            }
            // A frame that was simply dropped is not an error. Retry shortly; a run of skips falls back to x264.
            if (++m_skips < MaxSkips) return {};
        }
        // Hardware sessions can run out mid-stream. Actual errors fall back to x264 immediately.
        m_hardware = false;
        prepare(w, h);
        keyframe = true;
    }
    if (!m_cpu || !m_cpu->valid() || CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly)) {
        if (error) *error = true;
        return {};
    }
    const auto plane = [image](int i) { return static_cast<const uint8_t *>(CVPixelBufferGetBaseAddressOfPlane(image, i)); };
    const auto stride = [image](int i) { return int(CVPixelBufferGetBytesPerRowOfPlane(image, i)); };
    const auto l = m_cpu->encodeNv12(plane(0), stride(0), plane(1), stride(1), keyframe);
    CVPixelBufferUnlockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
    ++m_n;
    if (l.isEmpty()) {
        if (error) *error = true;
        return {};
    }
    return l.back();
}

// ScreenCaptureKit uses planar or interleaved Float32. The wire format is S16LE.
QByteArray Mac::audio(CMSampleBufferRef sample)
{
    if (!sample || !CMSampleBufferIsValid(sample) || !CMSampleBufferDataIsReady(sample)) return {};
    auto *type = CMSampleBufferGetFormatDescription(sample);
    const auto *f = type && CMFormatDescriptionGetMediaType(type) == kCMMediaType_Audio
        ? CMAudioFormatDescriptionGetStreamBasicDescription(type) : nullptr;
    const auto n = CMSampleBufferGetNumSamples(sample);
    if (!f || f->mFormatID != kAudioFormatLinearPCM || f->mSampleRate != 48000 || f->mChannelsPerFrame != 2 ||
        !(f->mFormatFlags & kAudioFormatFlagIsFloat) || f->mBitsPerChannel != 32 || n <= 0 || n > 16384) return {};
    struct { AudioBufferList list; AudioBuffer other; } b{};
    CMBlockBufferRef block = nullptr;
    // CoreMedia needs the exact list size, including for a single plane.
    const bool planar = f->mFormatFlags & kAudioFormatFlagIsNonInterleaved;
    if (f->mBytesPerFrame != (planar ? 4u : 8u) || (f->mFormatFlags & kAudioFormatFlagIsBigEndian)) return {};
    if (CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(sample, nullptr, &b.list, planar ? sizeof(b) : sizeof(b.list),
        nullptr, nullptr, kCMSampleBufferFlag_AudioBufferList_Assure16ByteAlignment, &block)) return {};
    if (b.list.mNumberBuffers != (planar ? 2u : 1u)) {
        if (block) CFRelease(block);
        return {};
    }
    QByteArray d(n * 4, Qt::Uninitialized);
    for (int c = 0; c < 2; ++c) {
        const auto &buf = planar && c ? b.other : b.list.mBuffers[0];
        if (!buf.mData || buf.mDataByteSize < n * (planar ? 4 : 8)) { d.clear(); break; }
        const float *p = static_cast<const float *>(buf.mData);
        for (int i = 0; i < n; ++i) {
            const float v = p[planar ? i : 2 * i + c];
            const auto s = std::isfinite(v) ? qint16(std::clamp(v * 32768.f, -32768.f, 32767.f)) : qint16(0);
            qToLittleEndian(s, d.data() + 4 * i + 2 * c);
        }
    }
    if (block) CFRelease(block);
    return d;
}
