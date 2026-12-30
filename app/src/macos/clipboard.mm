#import <AppKit/AppKit.h>
#include "mac.h"
#include "clipboard.h"
#include <QUrl>

namespace {
NSString *const marker = @"io.github.paell0.Pontella.clipboard";
NSString *const concealed = @"org.nspasteboard.ConcealedType";

class MacClipboard final : public ClipboardBackend
{
public:
    explicit MacClipboard(NSPasteboard *board) : m_board(board)
    {
        // QClipboard wakes on activation. changeCount tracks changes without reading contents.
        connect(&m_poll, &QTimer::timeout, this, [this] {
            const auto count = m_board.changeCount;
            if (std::exchange(m_count, count) != count) Q_EMIT changed();
        });
        m_poll.start(200);
    }

    void read(std::function<void(const QMimeData *)> done) override
    {
        const auto types = m_board.types;
        if ([types containsObject:marker] || [types containsObject:concealed] ||
            [types containsObject:@"org.nspasteboard.TransientType"]) { done(nullptr); return; }
        QMimeData m;
        if ([types containsObject:NSPasteboardTypeFileURL]) {
            QList<QUrl> urls;
            for (NSPasteboardItem *item in m_board.pasteboardItems) {
                NSString *text = [item stringForType:NSPasteboardTypeFileURL];
                if (!text) continue;
                NSURL *url = [NSURL URLWithString:text].filePathURL;
                if (url.fileURL && url.path) urls << QUrl::fromLocalFile(QString::fromNSString(url.path));
            }
            if (!urls.isEmpty()) m.setUrls(urls);
        } else if ([types containsObject:NSPasteboardTypeString]) {
            m.setText(QString::fromNSString([m_board stringForType:NSPasteboardTypeString]));
            if ([types containsObject:NSPasteboardTypeHTML]) m.setHtml(QString::fromNSString([m_board stringForType:NSPasteboardTypeHTML]));
        } else if ([types containsObject:NSPasteboardTypePNG] || [types containsObject:NSPasteboardTypeTIFF]) {
            NSData *d = [m_board dataForType:NSPasteboardTypePNG];
            if (!d) {
                NSData *tiff = [m_board dataForType:NSPasteboardTypeTIFF];
                if (tiff && tiff.length <= Clipboard::MaxSize)
                    d = [[NSBitmapImageRep imageRepWithData:tiff] representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
            }
            if (d && d.length <= Clipboard::MaxSize) m.setData("image/png", QByteArray::fromNSData(d));
        }
        done(&m);
    }

    void set(std::unique_ptr<QMimeData> m) override
    {
        if (!m) return;
        NSMutableArray<NSPasteboardItem *> *items = [NSMutableArray array];
        if (m->hasUrls()) {
            for (const auto &url : m->urls()) {
                if (!url.isLocalFile()) continue;
                NSPasteboardItem *item = [NSPasteboardItem new];
                [item setString:url.toNSURL().absoluteString forType:NSPasteboardTypeFileURL];
                [items addObject:item];
            }
        } else {
            NSPasteboardItem *item = [NSPasteboardItem new];
            if (m->hasText()) [item setString:m->text().toNSString() forType:NSPasteboardTypeString];
            if (m->hasHtml()) [item setString:m->html().toNSString() forType:NSPasteboardTypeHTML];
            if (m->hasFormat("image/png")) [item setData:m->data("image/png").toNSData() forType:NSPasteboardTypePNG];
            if (m->data("x-kde-passwordManagerHint") == "secret") [item setData:[NSData data] forType:concealed];
            [items addObject:item];
        }
        if (!items.count) return;
        [items.firstObject setString:@"1" forType:marker];
        [m_board clearContents];
        [m_board writeObjects:items];
        m_count = m_board.changeCount;
    }
private:
    NSPasteboard *m_board;
    NSInteger m_count = m_board.changeCount;
    QTimer m_poll;
};
}

std::unique_ptr<ClipboardBackend> Mac::clipboard(NSPasteboard *board) { return std::make_unique<MacClipboard>(board); }
std::unique_ptr<ClipboardBackend> Mac::clipboard() { return clipboard(NSPasteboard.generalPasteboard); }
