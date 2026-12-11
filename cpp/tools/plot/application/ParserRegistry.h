#pragma once

#include "tools/plot/domain/ParserSpec.h"

#include <QHash>
#include <QString>
#include <QStringList>

namespace egt::plot {

/// Per-source parser configuration for the plot tool.
///
/// A key is an opaque, non-empty source key as published by the source tool,
/// e.g. `serial|serial-3` or `net|net-1`. The registry never parses the key or
/// interprets its parts; it only maps the exact string to a ParserSpec.
///
/// Every spec that enters the registry has passed ParserSpec::validate(), so
/// spec() always returns a usable spec: the configured one for a known key,
/// otherwise the default. Invalid specs are rejected without changing the
/// previous value, and a rejected default leaves the old default in place.
///
/// Threading: GUI thread only. There is no locking and no global singleton;
/// create one registry per plot tool instance (or per document) and let worker
/// threads receive value copies through queued invocations, the same way
/// PlotSourceWorker::setSpec() is called today. Multi-threaded readers would
/// need external synchronization.
///
/// Copies are independent value copies: ParserSpec is a value type, so a
/// copied registry can be modified without affecting the original.
class ParserRegistry {
public:
    ParserRegistry() = default;

    /// Configure `key`. Validates first; on failure returns false, fills
    /// `error` (when non-null) and leaves any previous mapping untouched.
    /// An empty or whitespace-only key is rejected for the same reason.
    bool setSpec(const QString &key, const ParserSpec &spec, QString *error = nullptr);

    /// The configured spec for `key`, or defaultSpec() when the key is absent
    /// (or empty). Never fails and never returns an invalid spec.
    ParserSpec spec(const QString &key) const;

    /// Remove the mapping for `key`. Returns true when one existed; removing an
    /// absent or empty key is a no-op.
    bool remove(const QString &key);

    /// Remove every per-key mapping. The default spec is kept.
    void clear();

    bool contains(const QString &key) const;

    /// Configured keys in sorted order (deterministic for UI/persistence).
    /// The default spec is not a key and never appears here.
    QStringList keys() const;

    /// Number of configured keys, excluding the default.
    int size() const;

    /// Replace the fallback spec. Validated like setSpec(); on failure returns
    /// false, fills `error` and keeps the previous default.
    bool setDefaultSpec(const ParserSpec &spec, QString *error = nullptr);
    ParserSpec defaultSpec() const;

private:
    QHash<QString, ParserSpec> m_specs;
    ParserSpec m_default;
};

} // namespace egt::plot
