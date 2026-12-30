#pragma once
#include "devices.h"
#include <CoreMedia/CoreMedia.h>
#include <VideoToolbox/VideoToolbox.h>

namespace Mac {
// One per display or camera, confined to its capture queue.
class VideoEncoder
{
public:
    explicit VideoEncoder(bool camera = false, bool hardware = true) : m_camera(camera), m_hardware(hardware) {}
    ~VideoEncoder();
    VideoEncoder(const VideoEncoder &) = delete;
    VideoEncoder &operator=(const VideoEncoder &) = delete;
    Encoder::Packet encode(CVPixelBufferRef image, bool keyframe, bool *error = nullptr);
    bool usesHardware() const { return m_vt; }
private:
    void prepare(int w, int h);
    void close();
    bool m_camera, m_hardware;
    int m_w = 0, m_h = 0;
    int m_skips = 0;
    static constexpr int MaxSkips = 3;
    qint64 m_n = 0;
    VTCompressionSessionRef m_vt = nullptr;
    std::unique_ptr<Encoder> m_cpu;
};

QByteArray audio(CMSampleBufferRef sample);
}
