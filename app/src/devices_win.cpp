// Windows speakers, microphone (WASAPI) and camera (Media Foundation)
#include "devices.h"
#include "audio_win.h"
#include <QCoreApplication>
#include <QJsonArray>
#include <QPointer>
#include <atomic>
#include <cmath>
#include <functional>
#include <thread>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <initguid.h>
#include <windows.h>
#include <objbase.h>
#include <cguid.h> // before audio headers, which redefine GUID_NULL
#include <audioclient.h>
#include <audiopolicy.h>
#include <avrt.h>
#include <dmo.h>
#include <dshow.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mmdeviceapi.h>
#include <propsys.h>
#include <wmcodecdsp.h>
#include <wrl/client.h>
#include <wrl/implements.h>
extern "C" {
#include <libswresample/swresample.h>
}
using Microsoft::WRL::ComPtr;

namespace {
class WinSpeakers : public AudioOutput
{
public:
    WinSpeakers()
    {
        m_thread = std::thread([this] {
            audioLoop(m_stop, AudioMode::Render, [](auto *d) { return defaultDevice(eRender, eConsole, d); }, 2, true, [this](IUnknown *s, UINT32 n) {
                auto *r = static_cast<IAudioRenderClient *>(s);
                BYTE *b = nullptr;
                if (!n) return true;
                if (FAILED(r->GetBuffer(n, &b))) return false;
                m_buf.pop(reinterpret_cast<float *>(b), int(n));
                return SUCCEEDED(r->ReleaseBuffer(n, 0));
            }, [](IAudioClient *c) {
                // Opening the mic makes Windows duck other audio, as in a call: here what's playing IS the call
                ComPtr<IAudioSessionControl> s;
                ComPtr<IAudioSessionControl2> s2;
                if (SUCCEEDED(c->GetService(IID_PPV_ARGS(&s))) && SUCCEEDED(s.As(&s2))) s2->SetDuckingPreference(TRUE);
                return true;
            });
        });
    }
    ~WinSpeakers() override { m_stop = true; m_thread.join(); }
    void play(const QByteArray &pcm) override { m_buf.push(pcm); }
private:
    std::atomic<bool> m_stop = false;
    AudioJitterBuffer m_buf;
    std::thread m_thread;
};

class EchoBuffer : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IMediaBuffer>
{
public:
    STDMETHODIMP SetLength(DWORD n) override { if (n > sizeof m_b) return E_INVALIDARG; m_n = n; return S_OK; }
    STDMETHODIMP GetMaxLength(DWORD *n) override { *n = sizeof m_b; return S_OK; }
    STDMETHODIMP GetBufferAndLength(BYTE **b, DWORD *n) override { if (b) *b = m_b; if (n) *n = m_n; return S_OK; }
private:
    BYTE m_b[16384];
    DWORD m_n = 0;
};

// Without hardware echo cancellation, use Windows's: listens to both mic and default speakers
// and subtracts the latter. Outputs 22 kHz voice, plenty for speech. False if unavailable; otherwise doesn't return until told to stop.
bool softwareAec(const std::atomic<bool> &stop, const std::function<void(const char *, int)> &out)
{
    constexpr int Rate = 22050;
    const auto indexOf = [](EDataFlow flow, const QString &id) {
        ComPtr<IMMDeviceEnumerator> e;
        ComPtr<IMMDeviceCollection> c;
        UINT n = 0;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&e))) || FAILED(e->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &c)) || FAILED(c->GetCount(&n))) return -1;
        for (UINT i = 0; i < n; ++i) {
            ComPtr<IMMDevice> d;
            LPWSTR t = nullptr;
            if (FAILED(c->Item(i, &d)) || FAILED(d->GetId(&t))) continue;
            const bool match = !fromWide(t).compare(id, Qt::CaseInsensitive);
            CoTaskMemFree(t);
            if (match) return int(i);
        }
        return -1;
    };
    const QString mic = defaultDevice(eCapture, eCommunications), spk = defaultDevice(eRender, eConsole);
    const int im = indexOf(eCapture, mic), is = indexOf(eRender, spk);
    ComPtr<IMediaObject> o;
    ComPtr<IPropertyStore> p;
    if (im < 0 || is < 0 || FAILED(CoCreateInstance(CLSID_CWMAudioAEC, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&o))) || FAILED(o.As(&p))) return false;
    PROPVARIANT v{};
    v.vt = VT_I4;
    v.lVal = 0; // a microphone, with echo cancellation
    if (FAILED(p->SetValue(MFPKEY_WMAAECMA_SYSTEM_MODE, v))) return false;
    v.lVal = LONG((DWORD(is) << 16) | DWORD(im));
    if (FAILED(p->SetValue(MFPKEY_WMAAECMA_DEVICE_INDEXES, v))) return false;
    WAVEFORMATEX f{WAVE_FORMAT_PCM, 1, Rate, Rate * 2, 2, 16, 0};
    DMO_MEDIA_TYPE t{};
    t.majortype = MEDIATYPE_Audio;
    t.subtype = MEDIASUBTYPE_PCM;
    t.bFixedSizeSamples = TRUE;
    t.lSampleSize = 2;
    t.formattype = FORMAT_WaveFormatEx;
    t.cbFormat = sizeof f;
    t.pbFormat = reinterpret_cast<BYTE *>(&f);
    if (FAILED(o->SetOutputType(0, &t, 0)) || FAILED(o->AllocateStreamingResources())) return false;
    SwrContext *r = nullptr;
    const AVChannelLayout mono = AV_CHANNEL_LAYOUT_MONO;
    if (swr_alloc_set_opts2(&r, &mono, AV_SAMPLE_FMT_S16, 48000, &mono, AV_SAMPLE_FMT_S16, Rate, 0, nullptr) < 0 || swr_init(r) < 0) { swr_free(&r); return false; }
    auto b = Microsoft::WRL::Make<EchoBuffer>();
    std::vector<qint16> s(32768);
    bool gotAny = false;
    qint64 quietSince = GetTickCount64();
    for (int ticks = 1; !stop; ++ticks) {
        DMO_OUTPUT_DATA_BUFFER d{b.Get(), 0, 0, 0};
        do {
            d.dwStatus = 0;
            b->SetLength(0);
            DWORD x = 0;
            const HRESULT h = o->ProcessOutput(0, 1, &d, &x);
            if (FAILED(h)) { d.dwStatus = 0; quietSince = 0; break; }
            BYTE *q = nullptr;
            DWORD n = 0;
            b->GetBufferAndLength(&q, &n);
            if (h == S_FALSE || !n) break;
            const uint8_t *in[] = {q};
            uint8_t *dst[] = {reinterpret_cast<uint8_t *>(s.data())};
            const int m = swr_convert(r, dst, int(s.size()), in, int(n / 2));
            if (m > 0) out(reinterpret_cast<char *>(s.data()), m * 2);
            gotAny = true;
            quietSince = qint64(GetTickCount64());
        } while (d.dwStatus & DMO_OUTPUT_DATA_BUFFERF_INCOMPLETE);
        if (qint64(GetTickCount64()) - quietSince > 2000) break; // stopped producing audio, or never did
        if (ticks % 100 == 0 && (defaultDevice(eCapture, eCommunications) != mic || defaultDevice(eRender, eConsole) != spk)) break;
        Sleep(10);
    }
    o->FreeStreamingResources();
    swr_free(&r);
    return gotAny;
}

class WinMicrophone : public AudioInput
{
public:
    ~WinMicrophone() override { setOpen(false); }
    void setOpen(bool on) override
    {
        if (on == m_thread.joinable()) return;
        if (!on) { m_stop = true; m_thread.join(); return; }
        m_stop = false;
        m_thread = std::thread([this] {
            QByteArray pending;
            bool manual = false, canAec = true;
            const auto emitPcm = [&](const char *b, int n) {
                pending.append(b, n);
                for (; pending.size() >= 1920; pending.remove(0, 1920)) QMetaObject::invokeMethod(this, [this, t = pending.left(1920)] { if (m_thread.joinable()) Q_EMIT chunk(t); }, Qt::QueuedConnection);
            };
            audioLoop(m_stop, AudioMode::Capture, [](auto *d) { return defaultDevice(eCapture, eCommunications, d); }, 1, false, [&](IUnknown *s, UINT32) {
                auto *r = static_cast<IAudioCaptureClient *>(s);
                for (;;) {
                    BYTE *b;
                    UINT32 n;
                    DWORD f;
                    const HRESULT h = r->GetBuffer(&b, &n, &f, nullptr, nullptr);
                    if (h == AUDCLNT_S_BUFFER_EMPTY) return true;
                    if (FAILED(h)) return false;
                    if (f & AUDCLNT_BUFFERFLAGS_SILENT) { const QByteArray zero(n * 2, 0); emitPcm(zero.constData(), int(zero.size())); } else emitPcm(reinterpret_cast<char *>(b), int(n * 2));
                    r->ReleaseBuffer(n);
                }
            }, [&](IAudioClient *c) {
                ComPtr<IAudioEffectsManager> m;
                bool hwAec = false;
                AUDIO_EFFECT *l = nullptr;
                UINT32 n = 0;
                if (SUCCEEDED(c->GetService(IID_PPV_ARGS(&m))) && SUCCEEDED(m->GetAudioEffects(&l, &n)))
                    for (UINT32 i = 0; i < n; ++i) if (l[i].id == AUDIO_EFFECT_TYPE_ACOUSTIC_ECHO_CANCELLATION) {
                        if (l[i].state == AUDIO_EFFECT_STATE_OFF && l[i].canSetState) m->SetAudioEffectState(l[i].id, AUDIO_EFFECT_STATE_ON);
                        hwAec = true;
                    }
                CoTaskMemFree(l);
                manual = !hwAec && canAec;
                qInfo("microphone open, %s", hwAec ? "echo-cancelled" : manual ? "software echo cancellation" : "raw");
                return !manual;
            }, [&] { if (std::exchange(manual, false)) canAec = softwareAec(m_stop, emitPcm); });
        });
    }
private:
    std::atomic<bool> m_stop = false;
    std::thread m_thread;
};

// Control names match the earlier Puente, which the Camera app already understands.
struct ControlDesc { const char *name, *mode; bool camera; long prop; };
const ControlDesc Controls[] = {{"brightness", nullptr, false, VideoProcAmp_Brightness}, {"contrast", nullptr, false, VideoProcAmp_Contrast}, {"saturation", nullptr, false, VideoProcAmp_Saturation},
    {"sharpness", nullptr, false, VideoProcAmp_Sharpness}, {"exposureCompensation", nullptr, false, VideoProcAmp_Gain}, {"colorTemperature", "whiteBalanceMode", false, VideoProcAmp_WhiteBalance},
    {"exposureTime", "exposureMode", true, CameraControl_Exposure}, {"focusDistance", "focusMode", true, CameraControl_Focus}};

class WinCamera : public Camera
{
public:
    explicit WinCamera(const QString &id) : m_id(id) {}
    ~WinCamera() override { setActive(false); }
    void setActive(bool on) override
    {
        if (on == bool(m_state)) return;
        // Don't wait when turning off: some cameras take a while to release, and the next time will be a new thread
        if (!on) { m_state->stop = true; m_state.reset(); return; }
        m_state = std::make_shared<RunState>();
        std::thread([v = m_state, id = m_id, self = QPointer<WinCamera>(this)] { run(v, id, self); }).detach();
    }
    void applyControls(const QJsonObject &o) override { if (m_state) { const QMutexLocker c(&m_state->mu); m_state->wanted = o; m_state->dirty = true; } }
    void requestKeyframe() override { if (m_state) m_state->keyframe = true; }

    static HRESULT enumDevices(IMFActivate ***l, UINT32 *n)
    {
        ComPtr<IMFAttributes> a;
        MFCreateAttributes(&a, 1);
        a->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
        return MFEnumDeviceSources(a.Get(), l, n);
    }
    static QString readString(IMFActivate *a, REFGUID key)
    {
        LPWSTR t = nullptr;
        UINT32 n;
        if (FAILED(a->GetAllocatedString(key, &t, &n))) return {};
        const QString s = fromWide(t);
        CoTaskMemFree(t);
        return s;
    }

private:
    struct RunState {
        std::atomic<bool> stop = false, keyframe = true, dirty = false;
        QMutex mu;
        QJsonObject wanted;
    };
    using Self = QPointer<WinCamera>;
    template<class F> static void post(const std::shared_ptr<RunState> &v, F f)
    {
        // Queued on the app thread, which checks whether this camera is still the active one
        QMetaObject::invokeMethod(qApp, [v, f] { if (!v->stop) f(); }, Qt::QueuedConnection);
    }
    static const char *errorName(HRESULT h)
    {
        if (h == E_ACCESSDENIED) return "NotAllowedError";
        if (h == MF_E_VIDEO_RECORDING_DEVICE_PREEMPTED || h == HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION) || h == MF_E_HW_MFT_FAILED_START_STREAMING) return "NotReadableError";
        if (h == MF_E_NOT_FOUND || h == MF_E_VIDEO_RECORDING_DEVICE_INVALIDATED || h == HRESULT_FROM_WIN32(ERROR_DEVICE_NOT_CONNECTED) || h == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)) return "NotFoundError";
        return nullptr;
    }

    struct Range { long min, max, step, def, flags; };
    struct ControlIface {
        ComPtr<IAMVideoProcAmp> v;
        ComPtr<IAMCameraControl> c;
        bool range(const ControlDesc &m, Range *r) const
        {
            return m.camera ? c && c->GetRange(m.prop, &r->min, &r->max, &r->step, &r->def, &r->flags) == S_OK : v && v->GetRange(m.prop, &r->min, &r->max, &r->step, &r->def, &r->flags) == S_OK;
        }
        // "auto" and "manual" values are the same in both interfaces
        bool get(const ControlDesc &m, long *x, long *f) const { return m.camera ? c->Get(m.prop, x, f) == S_OK : v->Get(m.prop, x, f) == S_OK; }
        void set(const ControlDesc &m, long x, long f) const { if (m.camera) c->Set(m.prop, x, f); else v->Set(m.prop, x, f); }
    };
    // Exposure comes in powers of two of a second and is shown in tenths of a millisecond
    static double toWire(const ControlDesc &m, long x) { return m.prop == CameraControl_Exposure && m.camera ? std::exp2(double(x)) * 10000 : double(x); }
    static long fromWire(const ControlDesc &m, double x) { return std::lround(m.prop == CameraControl_Exposure && m.camera ? std::log2(std::max(x, 1e-4) / 10000) : x); }

    static QJsonObject readControls(const ControlIface &k)
    {
        QJsonObject caps, values, defaults;
        for (const auto &m : Controls) {
            Range r;
            long x, f;
            if (!k.range(m, &r) || !k.get(m, &x, &f)) continue;
            if (r.min < r.max) {
                caps[m.name] = QJsonObject{{"min", toWire(m, r.min)}, {"max", toWire(m, r.max)}, {"step", m.prop == CameraControl_Exposure && m.camera ? toWire(m, r.min) : double(r.step)}};
                values[m.name] = toWire(m, x);
                defaults[m.name] = toWire(m, r.def);
            }
            if (!m.mode) continue;
            QJsonArray modes;
            if (r.flags & VideoProcAmp_Flags_Auto) modes << "continuous";
            if (r.flags & VideoProcAmp_Flags_Manual) modes << "manual";
            caps[m.mode] = modes;
            values[m.mode] = f & VideoProcAmp_Flags_Auto ? "continuous" : "manual";
            defaults[m.mode] = r.flags & VideoProcAmp_Flags_Auto ? "continuous" : "manual";
        }
        return {{"capacidades", caps}, {"valores", values}, {"fabrica", defaults}};
    }
    static void writeControls(const ControlIface &k, const QJsonObject &o)
    {
        for (const auto &m : Controls) {
            Range r;
            if (!k.range(m, &r)) continue;
            const bool isAuto = m.mode && o[m.mode].toString() == "continuous";
            if (isAuto && (r.flags & VideoProcAmp_Flags_Auto)) k.set(m, r.def, VideoProcAmp_Flags_Auto);
            else if (o[m.name].isDouble() && (!m.mode || o[m.mode].toString() == "manual")) {
                long x = std::clamp(fromWire(m, o[m.name].toDouble()), r.min, r.max);
                if (r.step > 1) x = r.min + (x - r.min) / r.step * r.step;
                k.set(m, x, VideoProcAmp_Flags_Manual);
            } else if (m.mode && o[m.mode].toString() == "manual") { long x, f; if (k.get(m, &x, &f)) k.set(m, x, VideoProcAmp_Flags_Manual); }
        }
    }

    static HRESULT openDevice(const QString &id, ComPtr<IMFMediaSource> *s, ComPtr<IMFSourceReader> *r, UINT32 *w, UINT32 *h)
    {
        IMFActivate **l = nullptr;
        UINT32 n = 0;
        HRESULT e = enumDevices(&l, &n);
        if (FAILED(e)) return e;
        ComPtr<IMFActivate> picked;
        for (UINT32 i = 0; i < n; ++i) {
            if (!picked && (id.isEmpty() || readString(l[i], MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK) == id)) picked = l[i];
            l[i]->Release();
        }
        CoTaskMemFree(l);
        if (!picked) return MF_E_NOT_FOUND;
        if (FAILED(e = picked->ActivateObject(IID_PPV_ARGS(&*s)))) return e;
        ComPtr<IMFAttributes> a;
        MFCreateAttributes(&a, 1);
        a->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
        if (FAILED(e = MFCreateSourceReaderFromMediaSource(s->Get(), a.Get(), &*r))) return e;
        // Closest to 1280x720 at 30 fps
        ComPtr<IMFMediaType> best;
        double bestScore = 1e18;
        UINT32 num = 30, den = 1;
        for (DWORD i = 0;; ++i) {
            ComPtr<IMFMediaType> t;
            if (FAILED((*r)->GetNativeMediaType(DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM), i, &t))) break;
            UINT32 tw = 0, th = 0, fn = 0, fd = 1;
            MFGetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, &tw, &th);
            MFGetAttributeRatio(t.Get(), MF_MT_FRAME_RATE, &fn, &fd);
            if (!tw || !th || !fn || !fd) continue;
            const double q = std::abs(double(tw) - 1280) + std::abs(double(th) - 720) + std::abs(double(fn) / fd - 30) * 40;
            if (q < bestScore) { bestScore = q; best = t; *w = tw; *h = th; num = fn; den = fd; }
        }
        if (!best) return MF_E_INVALIDMEDIATYPE;
        (*r)->SetCurrentMediaType(DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr, best.Get());
        ComPtr<IMFMediaType> nv;
        MFCreateMediaType(&nv);
        nv->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        nv->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        MFSetAttributeSize(nv.Get(), MF_MT_FRAME_SIZE, *w, *h);
        MFSetAttributeRatio(nv.Get(), MF_MT_FRAME_RATE, num, den);
        return (*r)->SetCurrentMediaType(DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr, nv.Get());
    }

    static void run(const std::shared_ptr<RunState> &v, const QString &id, const Self &self)
    {
        const Com com;
        MFStartup(MF_VERSION, MFSTARTUP_LITE);
        {
            ComPtr<IMFMediaSource> s;
            ComPtr<IMFSourceReader> r;
            UINT32 w = 0, h = 0;
            HRESULT e = openDevice(id, &s, &r, &w, &h);
            if (SUCCEEDED(e)) {
                ControlIface k;
                s.As(&k.v);
                s.As(&k.c);
                Encoder enc(int(w) & ~1, int(h) & ~1, 30, 6000000);
                if (!enc.valid()) e = E_FAIL;
                bool first = true;
                while (SUCCEEDED(e) && !v->stop) {
                    DWORD f = 0;
                    ComPtr<IMFSample> sample;
                    e = r->ReadSample(DWORD(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, nullptr, &f, nullptr, &sample);
                    if (f & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)) e = FAILED(e) ? e : MF_E_VIDEO_RECORDING_DEVICE_INVALIDATED;
                    if (FAILED(e) || v->stop) break;
                    if (v->dirty.exchange(false)) {
                        QJsonObject o;
                        { const QMutexLocker c(&v->mu); o = v->wanted; }
                        writeControls(k, o);
                        post(v, [self, j = readControls(k)] { if (self) Q_EMIT self->report(j); });
                    }
                    if (!sample) continue;
                    if (std::exchange(first, false)) {
                        auto j = readControls(k);
                        j["nueva"] = true;
                        qInfo("camera: %ux%u, %s", w, h, qPrintable(enc.name()));
                        post(v, [self, j] { if (self) Q_EMIT self->report(j); });
                    }
                    ComPtr<IMFMediaBuffer> b;
                    ComPtr<IMF2DBuffer> b2;
                    BYTE *p = nullptr;
                    LONG stride = LONG(w);
                    if (FAILED(sample->GetBufferByIndex(0, &b))) continue;
                    const bool is2d = SUCCEEDED(b.As(&b2)) && SUCCEEDED(b2->Lock2D(&p, &stride));
                    DWORD len = 0;
                    if (!is2d && FAILED(b->Lock(&p, nullptr, &len))) continue;
                    DWORD total = 0;
                    b->GetCurrentLength(&total);
                    QList<Encoder::Packet> pkts;
                    if (stride > 0 && (is2d || len >= w * h * 3 / 2)) pkts = enc.encodeNv12(p, int(stride), p + size_t(stride) * h, int(stride), v->keyframe.exchange(false));
                    if (is2d) b2->Unlock2D(); else b->Unlock();
                    for (const auto &t : pkts) post(v, [self, t] { if (self) Q_EMIT self->frame(t.keyframe, t.data); });
                }
            }
            if (FAILED(e)) {
                const QString what = errorName(e) ? QString(errorName(e)) : QStringLiteral("0x%1").arg(uint(e), 8, 16, QChar('0'));
                post(v, [self, what] { if (self) Q_EMIT self->report({{"error", what}}); });
            }
            r.Reset();
            if (s) s->Shutdown();
        }
        MFShutdown();
    }
    const QString m_id;
    std::shared_ptr<RunState> m_state;
};
}

std::unique_ptr<AudioOutput> AudioOutput::create() { return std::make_unique<WinSpeakers>(); }
std::unique_ptr<AudioInput> AudioInput::create() { return std::make_unique<WinMicrophone>(); }
std::unique_ptr<Camera> Camera::create(const QString &id) { return std::make_unique<WinCamera>(id); }
QList<Camera::Info> Camera::list()
{
    QList<Info> l;
    const HRESULT c = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_LITE);
    IMFActivate **a = nullptr;
    UINT32 n = 0;
    if (SUCCEEDED(WinCamera::enumDevices(&a, &n))) {
        for (UINT32 i = 0; i < n; ++i) { l << Info{WinCamera::readString(a[i], MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK), WinCamera::readString(a[i], MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME)}; a[i]->Release(); }
        CoTaskMemFree(a);
    }
    MFShutdown();
    if (SUCCEEDED(c)) CoUninitialize();
    return l;
}
