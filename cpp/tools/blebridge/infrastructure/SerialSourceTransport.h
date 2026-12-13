#pragma once

#include "core/RawSource.h"
#include "tools/blebridge/application/BleBridgePorts.h"

#include <QMutex>
#include <QQueue>
#include <QString>

namespace egt::blebridge {

/// Transport adapter over the published `egt::IRawSource` (the serial tool).
///
/// It attaches to an already-open serial session and copies every RX chunk into
/// its own bounded queue (256 chunks / 1 MiB, dropping the oldest); the bridge
/// worker drains that queue on its own thread and parses there. Serial
/// callbacks run on the serial worker thread and therefore only lock, copy and
/// return - they never touch the bridge state or a widget.
///
/// `attach`, `detach`, `openSession`, `closeSession` and `send` are GUI-thread
/// operations (the source contract); `drain`, `droppedBytes` and
/// `queuedChunks` are safe from the bridge worker.
class SerialSourceTransport final : public BleBridgeTransportPort,
                                    public egt::IRawSourceListener {
public:
    explicit SerialSourceTransport(egt::IRawSource *source);
    ~SerialSourceTransport() override;

    SerialSourceTransport(const SerialSourceTransport &) = delete;
    SerialSourceTransport &operator=(const SerialSourceTransport &) = delete;

    // ---- BleBridgeTransportPort --------------------------------------------
    bool available() const override;
    QList<BridgeSession> sessions() const override;

    bool attach(const QString &sessionId, QString *error) override;
    void detach() override;

    QString openSession(const QString &endpoint, int baudRate, QString *error) override;
    void closeSession(const QString &sessionId) override;

    bool isAttached() const override;
    QString attachedSession() const override;
    bool sessionAlive() const override;

    qint64 send(const QByteArray &bytes, QString *error) override;

    void drain(QVector<QByteArray> *chunks) override;
    quint64 droppedBytes() const override;
    int queuedChunks() const override;

    // ---- egt::IRawSourceListener (serial worker thread) ---------------------
    void onRawChunk(const egt::RawChunk &chunk) override;
    void onSourceSessions(const QList<egt::SourceSessionInfo> &sessions) override;

private:
    egt::IRawSource *m_source = nullptr;
    mutable QMutex m_mutex;
    QString m_sessionId;
    QQueue<QByteArray> m_queue;
    int m_queuedBytes = 0;
    quint64 m_droppedBytes = 0;
    bool m_sessionAlive = false;
    bool m_subscribed = false;
};

} // namespace egt::blebridge
