#pragma once

#include "core/RawSource.h"

#include <QHash>
#include <QMutex>
#include <QObject>
#include <QString>

#include <memory>

namespace egt::plot {

/// A small byte-stream source for `tcp://`, `telnet://` and `udp://`
/// endpoints. It implements the same IRawSource contract as the serial tool so
/// PlotSourceWorker can consume either without knowing the transport.
class NetworkSource final : public QObject, public egt::IRawSource {
    Q_OBJECT
public:
    explicit NetworkSource(QObject *parent = nullptr);
    ~NetworkSource() override;

    QList<egt::SourceSessionInfo> sourceSessions() const override;
    QString openSession(const egt::SourceOpenRequest &request, QString *error) override;
    void closeSession(const QString &sessionId) override;
    qint64 send(const QString &sessionId, const QByteArray &bytes, QString *error) override;
    bool isEndpointBusy(const QString &endpoint) const override;
    void subscribe(egt::IRawSourceListener *listener) override;
    void unsubscribe(egt::IRawSourceListener *listener) override;
    void shutdown() override;

private:
    struct Entry;
    void dispatchRaw(const egt::RawChunk &chunk);
    void publishSessions();

    QHash<QString, std::shared_ptr<Entry>> m_sessions;
    QList<QString> m_order;
    QList<egt::IRawSourceListener *> m_listeners;
    mutable QMutex m_listenerMutex;
    int m_nextId = 1;
    bool m_shutdown = false;
};

} // namespace egt::plot
