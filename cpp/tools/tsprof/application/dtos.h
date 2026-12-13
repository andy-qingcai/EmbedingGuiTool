#pragma once

#include "tools/tsprof/domain/models.h"

#include <QMetaType>
#include <QString>

#include <memory>
#include <optional>

namespace egt::tsprof {

/// Immutable view of the timestamp session at a moment in time.
///
/// `report` is the last analysis that decoded at least a valid session header.
/// A failed read or a malformed header leaves the previous report on screen and
/// explains the failure in `error`. `notice` carries a non-fatal decode warning:
/// a truncated tail, a record cap, or a resynchronization after damage.
struct TsprofSnapshot {
    quint64 revision = 0;
    bool loading = false;
    std::optional<QString> sourcePath;
    /// The file currently being read/decoded, while `loading` is true.
    std::optional<QString> pendingPath;
    std::shared_ptr<const Analysis> report;
    std::optional<QString> error;
    std::optional<QString> notice;
};

using TsprofSnapshotPtr = std::shared_ptr<const TsprofSnapshot>;

} // namespace egt::tsprof

Q_DECLARE_METATYPE(egt::tsprof::TsprofSnapshot)
