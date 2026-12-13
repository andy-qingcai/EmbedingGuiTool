#pragma once

#include <QByteArray>
#include <QList>
#include <QString>

namespace egt::blebridge {

/// One serial session as the transport sees it (the generic source vocabulary
/// mapped onto the fields the pane shows).
struct BridgeSession {
    QString id;
    QString endpoint;
    int baudRate = 0;
    bool open = false;
    bool opening = false;
    QString error;
};

/// Outbound port of the bridge context: where frames go and where raw bytes
/// come from.
///
/// Implementations are adapters over a published byte source (today the serial
/// tool's `IRawSource`). Threading contract:
///
/// * `sessions`, `attach`, `detach`, `openSession`, `closeSession` and `send`
///   are called on the GUI thread only (the serial source requires it);
/// * `drain` is called on the bridge worker thread and must not block;
/// * every method is safe to call while the source's worker thread is invoking
///   the adapter's listener.
class BleBridgeTransportPort {
public:
    virtual ~BleBridgeTransportPort() = default;

    /// False when no byte source exists (the serial tool is not active).
    virtual bool available() const = 0;

    virtual QList<BridgeSession> sessions() const = 0;

    /// Subscribe to `sessionId` (must be an already-open session). Returns
    /// false with a sentence for an unknown/closed session or a missing source.
    virtual bool attach(const QString &sessionId, QString *error) = 0;
    /// Unsubscribe; returns only after no callback is in flight.
    virtual void detach() = 0;

    /// Ask the source to open a serial session at `baudRate`; returns the new
    /// session id (empty + error on synchronous refusal). Only ever called on
    /// an explicit user action.
    virtual QString openSession(const QString &endpoint, int baudRate, QString *error) = 0;
    virtual void closeSession(const QString &sessionId) = 0;

    virtual bool isAttached() const = 0;
    virtual QString attachedSession() const = 0;

    /// False once the attached session was closed or failed (reported through
    /// the source's session notifications).
    virtual bool sessionAlive() const = 0;

    /// Write one encoded frame. Returns the byte count, or -1 + error.
    virtual qint64 send(const QByteArray &bytes, QString *error) = 0;

    /// Swap out the bytes received since the last call (worker thread).
    virtual void drain(QVector<QByteArray> *chunks) = 0;

    /// Bytes the adapter dropped because the consumer fell behind.
    virtual quint64 droppedBytes() const = 0;
    /// Chunks currently waiting in the adapter's bounded queue.
    virtual int queuedChunks() const = 0;
};

} // namespace egt::blebridge
