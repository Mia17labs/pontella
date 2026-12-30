#pragma once
// Separate connection for a single stream (e.g. one monitor's video), so it doesn't stall the others.
// Always opened by the caller: this way the firewall only needs to allow incoming connections on one side.
#include "identity.h"
#include "messages.h"
#include <QPointer>
#include <QSslSocket>
#include <QTimer>

class Channel : public QObject
{
    Q_OBJECT
public:
    // Incoming: already verified by Network
    Channel(QSslSocket *s, const QString &type, int n, QObject *parent);
    Channel(Identity *self, const QString &address, quint16 port, const QByteArray &expected, const QString &type, int n, QObject *parent);
    ~Channel() override;
    QString type() const { return m_type; }
    int number() const { return m_n; }
    void send(char t, const QByteArray &d = {});
    qint64 pending() const { return m_sock ? m_sock->bytesToWrite() + m_sock->encryptedBytesToWrite() + m_queued : 0; }
    void start(); // after connecting signals
Q_SIGNALS:
    void ready();
    void message(char t, const QByteArray &d);
    void closed();
private:
    void setup();
    void onReadyRead();
    void close();
    void flushQueue();
    // Keep shared references to large payloads until each is sent, without concatenating them.
    struct Pending { char type; QByteArray data; };
    QList<Pending> m_queue;
    qsizetype m_sent = 0, m_queued = 0;
    messages::Partial m_receiving;
    quint32 maxMessage() const { return !m_ready ? 1024u : m_type == "portapapeles" ? 110u << 20 : 8u << 20; }
    QPointer<QSslSocket> m_sock;
    bool m_ready;
    QByteArray m_expected, m_greeting;
    QString m_type, m_address;
    int m_n;
    quint16 m_port = 0;
    QTimer m_timeout;
    friend class Tests;
};
