#pragma once
#include "monitor.h"
#include <CoreGraphics/CGEvent.h>
#include <functional>
#include <memory>

class QScreen;
class QWindow;
class Target;
class ClipboardBackend;
#ifdef __OBJC__
@class NSPasteboard;
#endif

namespace Mac {
quint32 displayId(QScreen *screen);
void cover(QWindow *window);
bool canControl();
bool canRecord();
bool hasVirtualDisplays();
void requestControl();
void requestRecording();
std::unique_ptr<ClipboardBackend> clipboard();
#ifdef __OBJC__
std::unique_ptr<ClipboardBackend> clipboard(NSPasteboard *board);
#endif
std::shared_ptr<void> keepAwake();
// Tests and --hidden: inspect input without posting it to the desktop.
std::unique_ptr<Target> targetWithoutInput(std::function<void(CGEventRef)> collect = {}, std::function<QPointF()> cursor = {},
                                            std::function<void(CGPoint)> warp = {});

// Quartz uses points; the protocol uses pixels.
struct Output {
    quint32 id;
    QRect points;
    QSize pixels;
};
QList<Monitor> arrange(const QList<Output> &outputs);
QPointF toPoints(QPointF position, const QRectF &pixels, const QRectF &points);

struct Display {
    quint32 id = 0;
    QSize pixels;
    std::shared_ptr<void> virtualDisplay;
};
Display createVirtual(int index, const Monitor &m);
}
