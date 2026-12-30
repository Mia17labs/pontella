#include "channel.h"
#include "link.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <QSslConfiguration>

Channel::Channel(QSslSocket *s, const QString &type, int n, QObject *parent) : QObject(parent), m_sock(s), m_ready(true), m_type(type), m_n(n)
{
    s->setParent(this);
    setup();
}

Channel::Channel(Identity *self, const QString &address, quint16 port, const QByteArray &expected, const QString &type, int n, QObject *parent)
    : QObject(parent), m_sock(new QSslSocket(this)), m_ready(false), m_expected(expected), m_type(type), m_address(address), m_n(n), m_port(port)
{
    m_greeting = QJsonDocument(QJsonObject{{"version", Link::Version}, {"quiere", "canal"}, {"tipo", type}, {"n", n}}).toJson(QJsonDocument::Compact);
    m_sock->setSslConfiguration(Link::tlsConfig(*self));
    setup();
    connect(m_sock, &QSslSocket::encrypted, this, [this] {
        const auto c = m_sock->peerCertificate();
        if (c.isNull() || c.digest(QCryptographicHash::Sha256) != m_expected) { close(); return; }
        m_sock->setSocketOption(QAbstractSocket::LowDelayOption, 1);
        messages::send(m_sock, 'H', m_greeting);
    });
}

Channel::~Channel() { if (m_sock) messages::detach(m_sock, this); }

void Channel::setup()
{
    connect(m_sock, &QSslSocket::readyRead, this, &Channel::onReadyRead);
    connect(m_sock, &QSslSocket::encryptedBytesWritten, this, &Channel::flushQueue, Qt::QueuedConnection);
    connect(m_sock, &QSslSocket::disconnected, this, &Channel::close);
    connect(m_sock, &QSslSocket::errorOccurred, this, [this] { if (!m_ready) close(); });
    m_timeout.setSingleShot(true);
    connect(&m_timeout, &QTimer::timeout, this, &Channel::close);
}

void Channel::start()
{
    if (!m_sock) return;
    if (m_ready) { messages::send(m_sock, 'R'); onReadyRead(); return; }
    m_timeout.start(6000);
    m_sock->connectToHostEncrypted(m_address, m_port);
}

void Channel::send(char t, const QByteArray &d)
{
    if (!m_sock || !m_ready) return;
    if (m_queue.isEmpty() && d.size() < (1 << 20)) { messages::send(m_sock, t, d); return; }
    if (m_queue.size() >= 4096 || d.size() + 5 > (256 << 20) - m_queued) { close(); return; }
    m_queue.append(Pending{t, d});
    m_queued += 5 + d.size();
    flushQueue();
}

void Channel::flushQueue()
{
    if (!m_sock || m_queue.isEmpty() || m_sock->bytesToWrite() + m_sock->encryptedBytesToWrite() > 512 * 1024) return;
    const auto &p = m_queue.constFirst();
    if (!m_sent) {
        if (!messages::writeHeader(m_sock, p.type, p.data.size())) { close(); return; }
        m_queued -= 5;
    }
    const auto n = std::min<qsizetype>(256 * 1024, p.data.size() - m_sent);
    if (n && m_sock->write(p.data.constData() + m_sent, n) != n) { close(); return; }
    m_sent += n;
    m_queued -= n;
    if (m_sent == p.data.size()) { m_queue.removeFirst(); m_sent = 0; }
    m_sock->flush();
}

void Channel::onReadyRead()
{
    char t;
    QByteArray d;
    while (m_sock) {
        const auto h = messages::read(m_sock, maxMessage(), &t, &d, &m_receiving);
        if (h == messages::ReadStatus::None) return;
        if (h == messages::ReadStatus::TooLarge) { close(); return; }
        if (m_ready) { Q_EMIT message(t, d); continue; }
        if (t != 'R') { close(); return; }
        m_ready = true;
        m_timeout.stop();
        Q_EMIT ready();
    }
}

void Channel::close()
{
    if (!m_sock) return;
    m_timeout.stop();
    auto *s = m_sock.data();
    m_sock = nullptr;
    messages::detach(s, this);
    Q_EMIT closed();
}
