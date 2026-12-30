#pragma once
// Wire format for all messages: 1-byte type, 4-byte length (little endian), then payload
#include <QSslSocket>
#include <QTimer>
#include <QtEndian>
#include <utility>

namespace messages {
inline bool writeHeader(QSslSocket *s, char t, qsizetype size)
{
    char h[5] = {t};
    qToLittleEndian(quint32(size), h + 1);
    return s->write(h, 5) == 5;
}
inline void send(QSslSocket *s, char t, const QByteArray &d = {})
{
    if (!writeHeader(s, t, d.size())) return;
    s->write(d);
    s->flush();
}
enum class ReadStatus { None, Ready, TooLarge };
// Large channel messages go straight into their final buffer as the TLS records arrive.
struct Partial {
    QByteArray data;
    qsizetype filled = 0;
    char type = 0;
};
inline ReadStatus read(QSslSocket *s, quint32 limit, char *t, QByteArray *d, Partial *part = nullptr)
{
    if (!part || part->data.isEmpty()) {
        if (s->bytesAvailable() < 5) return ReadStatus::None;
        const QByteArray h = s->peek(5);
        const quint32 n = qFromLittleEndian<quint32>(h.constData() + 1);
        if (n > limit) return ReadStatus::TooLarge;
        if (s->bytesAvailable() >= 5 + qint64(n)) {
            s->read(5);
            *t = h[0];
            *d = s->read(n);
            return ReadStatus::Ready;
        }
        if (!part || n < (1 << 20) || s->bytesAvailable() == 5) return ReadStatus::None;
        s->read(5);
        part->type = h[0];
        part->data = QByteArray(n, Qt::Uninitialized);
        part->filled = 0;
    }
    const auto got = s->read(part->data.data() + part->filled, part->data.size() - part->filled);
    if (got <= 0) return ReadStatus::None;
    part->filled += got;
    if (part->filled < part->data.size()) return ReadStatus::None;
    *t = part->type;
    *d = std::exchange(part->data, {});
    return ReadStatus::Ready;
}
// Close gracefully: the last bytes sent still make it out even if the owner is destroyed right away
inline void detach(QSslSocket *s, QObject *owner)
{
    s->disconnect(owner);
    s->setParent(nullptr);
    QObject::connect(s, &QSslSocket::disconnected, s, &QObject::deleteLater);
    QTimer::singleShot(2000, s, [s] { s->abort(); s->deleteLater(); });
    s->disconnectFromHost();
}
}
