#include "devices.h"
#include <QMutexLocker>
#include <algorithm>
#include <cmath>

void AudioJitterBuffer::push(const QByteArray &pcm)
{
    const QMutexLocker lock(&m_mu);
    const auto *s = reinterpret_cast<const qint16 *>(pcm.constData());
    for (qsizetype i = 0, n = pcm.size() / 4; i < n; ++i, ++m_w)
        for (int k = 0; k < 2; ++k) m_buf[size_t((m_w % Size) * 2 + k)] = float(s[i * 2 + k]) / 32768;
}

void AudioJitterBuffer::pop(float *out, int n)
{
    const QMutexLocker lock(&m_mu);
    m_clock += n;
    std::fill(out, out + n * 2, 0.f);
    qint64 avail = m_w - m_r;
    if (avail > m_target + 9600) { m_r = m_w - m_target; m_frac = 0; avail = m_target; }
    if (!m_playing && avail >= m_target) { m_playing = true; m_avg = double(avail); }
    if (m_playing && avail < n + 8) { m_playing = false; m_emptyAt = m_clock; return; }
    if (!m_playing) return;
    // If it came back right away it was a network hiccup; otherwise playback stopped and it doesn't count
    if (m_emptyAt >= 0 && m_clock - m_emptyAt < 48000 * 4 / 10) { ++m_underruns; m_target = std::min(7200, m_target + 720); }
    m_emptyAt = -1;
    m_avg += (double(avail) - m_avg) * .01;
    const double err = m_avg - m_target, rate = err > 960 ? 1.004 : err < -960 ? .996 : 1;
    if (rate == 1) m_frac = 0;
    for (int i = 0; i < n; ++i) {
        for (int k = 0; k < 2; ++k) {
            const float a = m_buf[size_t((m_r % Size) * 2 + k)], b = m_buf[size_t(((m_r + 1) % Size) * 2 + k)];
            out[i * 2 + k] = a + (b - a) * float(m_frac);
        }
        m_frac += rate;
        const auto q = qint64(m_frac);
        m_r += q;
        m_frac -= double(q);
    }
}

AudioJitterBuffer::Stats AudioJitterBuffer::stats() const { const QMutexLocker lock(&m_mu); return {m_underruns, m_avg / 48, m_target / 48.}; }
