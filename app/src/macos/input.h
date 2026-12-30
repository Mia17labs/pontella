#pragma once
#include <QList>
#include <QPointF>
@class NSEvent;
class Capture;

namespace Mac {
// Translate AppKit events without installing an event monitor.
class Input
{
public:
    explicit Input(Capture &capture) : m_capture(capture) {}
    bool process(NSEvent *event, double scale);
    void releaseAll();
private:
    Capture &m_capture;
    QList<quint16> m_pressed;
    QPointF m_remainder;
};
}
