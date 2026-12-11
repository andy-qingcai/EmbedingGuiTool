#pragma once

#include "core/RawSource.h"
#include "core/source/SourceHub.h"

#include <QHash>
#include <QMutex>
#include <QString>

namespace egt::serial {

/// Publishes the serial tool's sessions into the workbench source catalogue and
/// fans out RX chunks per session.
///
/// The serial tool's own `IRawSource` stays as it is (autotest and existing
/// callers keep using it); this adapter is the only place that maps the serial
/// vocabulary onto the generic source catalogue:
///
/// * id: `serial:<session id>` (the provider namespace keeps ids unique)
/// * delivery: Push - a port cannot be paused
/// * time base: Monotonic (RawChunk::monotonicNs is steady_clock)
///
/// The adapter subscribes to `IRawSource` once, on behalf of every per-source
/// listener, and forwards under its own lock: `unsubscribe` therefore returns
/// only after no callback is in flight, without touching the serial service's
/// threading rules. Listeners must only enqueue or copy and must not call back
/// into this provider from onRawChunk (the lock is not recursive).
/// subscribe/unsubscribe are GUI-thread operations; only onRawChunk runs on
/// the serial worker thread.
///
/// `sources()` shows sessions the service reports as open/opening/error; a
/// closed session disappears from the catalogue. The adapter does not announce
/// changes by itself: the serial module connects the service's `sessionChanged`
/// signal to `SourceHub::notifySourcesChanged()` when it wires the hub.
class SerialSourceProvider final : public egt::ISourceProvider,
                                   public egt::ISourceOpener,
                                   public egt::IRawSourceListener {
public:
    explicit SerialSourceProvider(egt::IRawSource *source);
    ~SerialSourceProvider() override;

    SerialSourceProvider(const SerialSourceProvider &) = delete;
    SerialSourceProvider &operator=(const SerialSourceProvider &) = delete;

    // egt::ISourceProvider
    QString providerId() const override { return QStringLiteral("serial"); }
    QList<egt::SourceInfo> sources() const override;
    bool subscribe(const QString &sourceId, egt::IRawSourceListener *listener) override;
    void unsubscribe(const QString &sourceId, egt::IRawSourceListener *listener) override;

    // egt::ISourceOpener
    QList<egt::SourceKind> kinds() const override { return {egt::SourceKind::Serial}; }
    /// Opens with the service default baud rate (115200); `capture` asks the
    /// service to record raw bytes plus a readable log.
    QString openSource(egt::SourceKind kind, const QString &endpoint, bool capture,
                       QString *error) override;
    bool isEndpointBusy(const QString &endpoint) const override;

    // egt::IRawSourceListener (serial worker thread): forward only.
    void onRawChunk(const egt::RawChunk &chunk) override;
    void onSourceSessions(const QList<egt::SourceSessionInfo> &) override {}

    static QString idFor(const QString &nativeId);
    static QString nativeFor(const QString &sourceId);

private:
    egt::IRawSource *m_source = nullptr;
    mutable QMutex m_mutex;
    QHash<QString, QList<egt::IRawSourceListener *>> m_listeners; // native id -> listeners
    bool m_subscribed = false;
};

} // namespace egt::serial
