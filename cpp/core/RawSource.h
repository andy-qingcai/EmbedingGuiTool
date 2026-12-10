#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QMetaType>

namespace egt {

/// A chunk of bytes received from one source session.
///
/// The serial tool publishes RX chunks through this DTO. Consumers (plot,
/// heatmap, autotest) subscribe and immediately copy the chunk into their own
/// bounded queue; they never read the port or its ring directly.
struct RawChunk {
    QString sessionId;
    quint64 sequence = 0;
    qint64 monotonicNs = 0;
    QByteArray bytes;
    /// True when the producer dropped bytes before this chunk (consumer too
    /// slow, upstream ring overflow). Consumers must mark a data gap.
    bool gap = false;
};

enum class SourceState {
    Opening,
    Open,
    Closing,
    Closed,
    Error,
};

struct SourceSessionInfo {
    QString id;
    QString endpoint;
    int baudRate = 115200;
    SourceState state = SourceState::Closed;
    bool capturing = false;
    QString capturePath;
    QString error;
    quint64 rxBytes = 0;
    quint64 txBytes = 0;
};

struct SourceOpenRequest {
    QString endpoint;
    int baudRate = 115200;
    /// Start the producer's on-disk capture (raw bytes + readable log).
    bool capture = false;
};

/// Observer of raw chunks. Callbacks run on the source's worker thread:
/// implementations must only enqueue or copy and return; they must not touch
/// widgets, block, or call back into the source.
class IRawSourceListener {
public:
    virtual ~IRawSourceListener() = default;

    virtual void onRawChunk(const RawChunk &chunk) = 0;
    virtual void onSourceSessions(const QList<SourceSessionInfo> &) {}
};

/// The application interface the serial tool publishes to other tools.
///
/// This is intentionally narrower than the serial tool's own facade: consumers
/// get session discovery, open/close/send and RX chunks, not framing or UI.
/// Implementations own a worker thread per session; `openSession` returns as
/// soon as the request is accepted, and the outcome arrives through
/// `onSourceSessions`. Methods with an `error` out-parameter return an empty id
/// / -1 and fill a user-visible message on synchronous validation failure.
class IRawSource {
public:
    virtual ~IRawSource() = default;

    virtual QList<SourceSessionInfo> sourceSessions() const = 0;
    virtual QString openSession(const SourceOpenRequest &request, QString *error) = 0;
    virtual void closeSession(const QString &sessionId) = 0;
    virtual qint64 send(const QString &sessionId, const QByteArray &bytes, QString *error) = 0;
    virtual bool isEndpointBusy(const QString &endpoint) const = 0;

    /// Register/unregister on the GUI thread. `unsubscribe` must return only
    /// after no callback is in flight for this listener.
    virtual void subscribe(IRawSourceListener *listener) = 0;
    virtual void unsubscribe(IRawSourceListener *listener) = 0;

    /// Close every session and stop the workers. Idempotent.
    virtual void shutdown() = 0;
};

} // namespace egt

Q_DECLARE_METATYPE(egt::RawChunk)
