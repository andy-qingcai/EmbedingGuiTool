#pragma once

#include "core/RawSource.h"

#include <QList>
#include <QString>

#include <optional>

namespace egt {

/// What kind of transport or file produced a source.
enum class SourceKind {
    Serial,
    Tcp,
    Udp,
    Rtt,
    File,
    Synthetic,
};

QString sourceKindName(SourceKind kind);

/// What a source's timestamps mean. Consumers that build a time axis must read
/// this instead of assuming a clock: a file has no clock at all and a synthetic
/// demo has a made-up one.
enum class SourceTimeBase {
    Monotonic,      ///< RawChunk::monotonicNs = steady_clock nanoseconds
    Wall,           ///< RawChunk::monotonicNs = wall clock nanoseconds
    SyntheticIndex, ///< no clock; consumers count rows or bytes
    None,
};

/// How bytes reach a consumer.
///
/// * Push: a live transport calls the listener on its own worker thread. The
///   consumer must copy into a bounded queue and accept drops; a serial port
///   cannot be paused.
/// * Pull: the consumer reads on its own worker thread, so a finite source
///   (a log file) is lossless and the consumer sets the pace.
enum class SourceDelivery {
    Push,
    Pull,
};

enum class SourceCapability : quint32 {
    None = 0,
    Read = 1u << 0,
    Open = 1u << 1,
    Send = 1u << 2,
    Close = 1u << 3,
};

inline SourceCapability operator|(SourceCapability left, SourceCapability right)
{
    return static_cast<SourceCapability>(static_cast<quint32>(left)
                                         | static_cast<quint32>(right));
}

inline bool hasCapability(SourceCapability set, SourceCapability wanted)
{
    return (static_cast<quint32>(set) & static_cast<quint32>(wanted))
        == static_cast<quint32>(wanted);
}

/// One attachable source, as the catalogue publishes it.
///
/// `id` is namespaced by the provider ("serial:serial-1", "file:2") so sources
/// from different tools can never collide; `nativeId` is the provider's own
/// name for it and is what RawChunk::sessionId carries. Consumers attach by
/// `id` and filter incoming chunks by `nativeId`.
struct SourceInfo {
    QString id;
    QString nativeId;
    SourceKind kind = SourceKind::Synthetic;
    QString title;
    SourceTimeBase timeBase = SourceTimeBase::Monotonic;
    SourceDelivery delivery = SourceDelivery::Push;
    SourceCapability capabilities = SourceCapability::Read;
    SourceState state = SourceState::Closed;
    /// Human-readable extra (last error, capture path, file size, ...).
    QString detail;

    bool canRead() const { return hasCapability(capabilities, SourceCapability::Read); }
    bool isOpen() const { return state == SourceState::Open; }
};

/// A producer's sources. One implementation per tool; the tool owns it and
/// registers it with the hub while the tool is active.
class ISourceProvider {
public:
    virtual ~ISourceProvider() = default;

    /// Namespace this provider's ids live in ("serial", "file", ...).
    virtual QString providerId() const = 0;

    /// Must be callable from the GUI thread at any time and must not block:
    /// the hub calls it on every catalogue query.
    virtual QList<SourceInfo> sources() const = 0;

    /// Register a listener for one source id. Called on the GUI thread; the
    /// listener then runs on this provider's worker thread and must only
    /// enqueue or copy. False means "no such source".
    virtual bool subscribe(const QString &sourceId, IRawSourceListener *listener) = 0;

    /// Must return only after no callback is in flight for this listener: the
    /// consumer may destroy it right after this returns.
    virtual void unsubscribe(const QString &sourceId, IRawSourceListener *listener) = 0;
};

/// A pull-mode source's read side. Implemented by the same provider object.
class ISourceReader {
public:
    virtual ~ISourceReader() = default;

    /// One non-blocking read attempt for `sourceId`.
    /// Returns the bytes read; sets *eof when the source is exhausted. An empty
    /// result with *eof == false means "nothing available yet". Fill *error
    /// (Chinese) and return empty on failure; the consumer reports it.
    virtual QByteArray read(const QString &sourceId, int maxBytes, bool *eof,
                            QString *error) = 0;

    /// The consumer stopped reading; the source may be rewound for a later
    /// attach. Must be called from the reading thread.
    virtual void release(const QString &sourceId) = 0;
};

/// Opening a source that does not exist yet (a port, a listener, a connection).
///
/// Kept separate from `ISourceProvider` on purpose: a consumer that only wants
/// to read must not be able to turn hardware on by accident.
class ISourceOpener {
public:
    virtual ~ISourceOpener() = default;

    virtual QList<SourceKind> kinds() const = 0;

    /// Open `endpoint`; returns the hub-scoped source id, or an empty string
    /// with a Chinese error. The outcome is asynchronous: the source appears
    /// in the catalogue once it is open.
    virtual QString openSource(SourceKind kind, const QString &endpoint, bool capture,
                               QString *error) = 0;

    virtual bool isEndpointBusy(const QString &endpoint) const = 0;
};

/// Notified on the GUI thread when sources appear, disappear or change state.
class ISourceCatalogListener {
public:
    virtual ~ISourceCatalogListener() = default;
    virtual void onSourcesChanged() = 0;
};

/// The workbench's source catalogue.
///
/// Every tool publishes what it can feed; every consumer attaches by id without
/// knowing whether the bytes come from a serial port, a socket, RTT or a file.
///
/// The hub only stores providers and forwards calls: dispatch, its thread and
/// its guarantees stay with the provider (one owner thread each). It lives on
/// the GUI thread and is never touched from a worker.
///
/// Lifetime rules (the hub does not own providers or listeners):
/// * A provider must be detached by every consumer and removed from the hub
///   before it is destroyed; `removeProvider` drops the entry without calling
///   back into the provider (a provider whose owner is shutting down must stop
///   its own dispatch).
/// * Duplicate source ids across providers are ignored, first provider wins,
///   for listing, lookup and attach alike.
class SourceHub {
public:
    SourceHub() = default;
    SourceHub(const SourceHub &) = delete;
    SourceHub &operator=(const SourceHub &) = delete;

    void addProvider(ISourceProvider *provider);
    void removeProvider(ISourceProvider *provider);

    /// Every published source, providers in registration order. Duplicate ids
    /// are ignored (first provider wins).
    QList<SourceInfo> sources() const;
    std::optional<SourceInfo> source(const QString &id) const;

    /// Push-mode attach. False when the id is unknown or the source is not
    /// readable. `listener` then receives on the provider's worker thread.
    bool attach(const QString &id, IRawSourceListener *listener);
    void detach(const QString &id, IRawSourceListener *listener);

    /// Pull-mode read side of `id`, or nullptr when it is not a pull source.
    ISourceReader *reader(const QString &id) const;

    /// The opener that can create `kind`, or nullptr.
    ISourceOpener *openerFor(SourceKind kind) const;
    QString openSource(SourceKind kind, const QString &endpoint, bool capture,
                       QString *error);
    bool isEndpointBusy(const QString &endpoint) const;

    void addCatalogListener(ISourceCatalogListener *listener);
    void removeCatalogListener(ISourceCatalogListener *listener);
    /// Providers call this (on the GUI thread) after their source set or a
    /// source state changed.
    void notifySourcesChanged();

private:
    ISourceProvider *providerFor(const QString &id) const;

    QList<ISourceProvider *> m_providers;
    QList<ISourceCatalogListener *> m_catalogListeners;
};

} // namespace egt
