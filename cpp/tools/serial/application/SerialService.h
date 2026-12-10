#pragma once

#include "core/RawSource.h"
#include "tools/serial/application/SerialApi.h"
#include "tools/serial/domain/SerialConfig.h"

#include <QHash>
#include <QList>
#include <QMutex>
#include <QObject>
#include <QString>

#include <memory>

class QThread;

namespace egt::serial {

class SerialWorker;

struct SerialSessionEntry;

/// Owns every serial session and implements the narrow IRawSource interface
/// published to plot/heatmap/autotest. One worker thread per session; this
/// object and all listener bookkeeping live on the GUI thread.
class SerialService final : public QObject, public ISerialApi, public egt::IRawSource {
    Q_OBJECT
public:
    explicit SerialService(const QString &workspace, QObject *parent = nullptr);
    ~SerialService() override;

    // ISerialApi
    QList<PortInfo> listPorts(QString *error) override;
    QString openSession(const SerialConfig &config, bool capture, QString *error) override;
    void closeSession(const QString &sessionId) override;
    void closeAll() override;
    qint64 send(const QString &sessionId, const QByteArray &payload, QString *error) override;
    bool isEndpointBusy(const QString &endpoint) const override;
    QList<SessionSnapshot> sessions() const override;
    std::optional<SessionSnapshot> session(const QString &sessionId) const override;
    void setFraming(const QString &sessionId, FramingMode mode) override;
    void setCapture(const QString &sessionId, bool enabled) override;
    void subscribe(SerialListener *listener) override;
    void unsubscribe(SerialListener *listener) override;
    void shutdown() override;

    // egt::IRawSource
    QList<egt::SourceSessionInfo> sourceSessions() const override;
    QString openSession(const egt::SourceOpenRequest &request, QString *error) override;
    void subscribe(egt::IRawSourceListener *listener) override;
    void unsubscribe(egt::IRawSourceListener *listener) override;

signals:
    void recordsReady(const QString &sessionId,
                      const QList<egt::serial::StreamRecord> &records);
    void sessionChanged(const egt::serial::SessionSnapshot &snapshot);
    void sessionFailed(const QString &sessionId, const QString &message);

private:
    SerialSessionEntry *findEntry(const QString &sessionId) const;
    QString nextSessionId();
    void onOpened(const QString &sessionId, bool ok, const QString &message);
    void onClosed(const QString &sessionId);
    void onFailure(const QString &sessionId, const QString &message);
    void onRecords(const QString &sessionId, const QList<StreamRecord> &records);
    void onStats(const QString &sessionId, quint64 rx, quint64 tx, quint64 dropped, int rate);
    void publish(const QString &sessionId);
    void notifySerialListeners(const SessionSnapshot &snapshot);
    void notifyRawSessions();
    void dispatchRaw(const egt::RawChunk &chunk);
    void stopEntry(SerialSessionEntry *entry, bool waitForWorker);

    QHash<QString, std::shared_ptr<SerialSessionEntry>> m_sessions;
    QList<QString> m_order;
    QList<SerialListener *> m_serialListeners;
    QList<egt::IRawSourceListener *> m_rawListeners;
    mutable QMutex m_listenerMutex;
    QString m_workspace;
    int m_nextId = 1;
    bool m_shutdownDone = false;
};

} // namespace egt::serial
