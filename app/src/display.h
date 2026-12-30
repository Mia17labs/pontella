#pragma once
// A lent monitor: a window covering it completely and displaying incoming video. One decoder thread per monitor.
#include "monitor.h"
#include <QMutex>
#include <QSize>
#include <QWaitCondition>
#include <QWindow>
#include <atomic>
#include <deque>
#include <memory>
#include <thread>
struct AVFrame;
struct wl_callback;

// H.264 to frames, using hardware if available. Never buffers ahead: one frame in, that same frame out.
class Decoder
{
public:
    explicit Decoder(bool tryHardware = true);
    ~Decoder();
    // The frame (NV12 or YUV420P, in memory) stays valid until the next call; null if none came out
    const AVFrame *decode(const QByteArray &h264, bool *error);
    bool usesHardware() const { return m_hw; }
#ifdef Q_OS_MACOS
    // Let AppKit display the original CVPixelBuffer instead of copying it to system memory.
    void keepVideoToolboxFrames() { m_native = true; }
#endif
private:
    struct Impl;
    std::unique_ptr<Impl> d;
    bool m_hw = false;
#ifdef Q_OS_MACOS
    bool m_native = false;
#endif
};

class DisplayWindow : public QWindow
{
    Q_OBJECT
public:
    DisplayWindow(int n, const Monitor &m, bool hidden);
    ~DisplayWindow() override;
    void pushFrame(bool keyframe, const QByteArray &h264);
    void setShown(bool on);
    QSize videoSize() const { return {m_vw, m_vh}; } // empty until first frame
    struct Stats { int frames = 0; double ms = 0; bool hw = false; QRgb center = 0; QSize size; };
    Stats stats(); // since last time
Q_SIGNALS:
    void firstFrame();
    void keyframeNeeded();
protected:
    void exposeEvent(QExposeEvent *) override;
#ifndef Q_OS_MACOS
    bool nativeEvent(const QByteArray &type, void *message, qintptr *result) override;
#endif
private:
    void run();
#ifdef Q_OS_MACOS
    void paint();
    struct Presentation;
    std::unique_ptr<Presentation> m_presentation;
    bool m_paintQueued = false;
#else
    void requestFrame();
    void moveToMonitor();
#endif
    struct Packet { bool keyframe; QByteArray data; };
    const int m_n;
    const Monitor m_mon;
    const bool m_hidden;
    std::atomic<int> m_vw = 0, m_vh = 0;
    std::atomic<bool> m_shown = false, m_stop = false;
    bool m_waiting = true;
    QMutex m_mu;
    QWaitCondition m_cond;
#ifndef Q_OS_MACOS
    bool m_repaint = false, m_free = false, m_pendingFrame = false;
    QMutex m_painting; // prevent the window from disappearing mid-paint
    wl_callback *m_frameCb = nullptr; // on Wayland, the next frame to be requested by the compositor
    std::unique_ptr<class QOpenGLContext> m_gl;
#endif
    std::deque<Packet> m_queue;
    qsizetype m_queuedBytes = 0;
    Stats m_stats;
    std::thread m_thread;
};
