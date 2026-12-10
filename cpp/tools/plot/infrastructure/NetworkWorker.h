#pragma once

#include "core/RawSource.h"

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QUrl>

class QTcpSocket;
class QUdpSocket;

namespace egt::plot {

/// One TCP/telnet/UDP connection on its own thread. Produces RawChunks for the
/// plot source worker; it does not capture or format anything.
class NetworkWorker final : public QObject {
    Q_OBJECT
public:
    NetworkWorker(QString sessionId, QUrl url, QObject *parent = nullptr);
    ~NetworkWorker() override;

public slots:
    void start();
    void stop();
    void write(const QByteArray &bytes);

signals:
    void opened(bool ok, const QString &message);
    void closed();
    void failure(const QString &message);
    void rawChunk(const egt::RawChunk &chunk);

private slots:
    void onConnected();
    void onReadyRead();
    void onSocketError();

private:
    void emitChunk(const QByteArray &bytes);

    QString m_sessionId;
    QUrl m_url;
    QTcpSocket *m_tcp = nullptr;
    QUdpSocket *m_udp = nullptr;
    QByteArray m_telnetState;
    quint64 m_sequence = 0;
    bool m_connected = false;
    bool m_closedEmitted = false;
};

} // namespace egt::plot
