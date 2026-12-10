#pragma once

#include "tools/firmware/domain/diff.h"
#include "tools/firmware/domain/report.h"

#include <QMetaType>
#include <QString>

#include <memory>
#include <optional>

namespace egt::firmware {

/// Immutable view of the firmware session at a moment in time.
///
/// `elf` / `map` hold the last report that parsed successfully and stays on
/// screen while a new file is being read, or after a read failed. The failure
/// is in `error`; `pendingPath` / `pendingKind` say what is currently being
/// read, and `pendingBaseline` says that read is a comparison baseline rather
/// than the current image.
///
/// `baseline*` and `diff` are the last successful comparison: the baseline
/// report, its path/kind and the size diff against the current report. They
/// survive a failed baseline read but are dropped by a successful current load
/// and by `clearBaseline()`.
struct FirmwareSnapshot {
    quint64 revision = 0;
    bool loading = false;
    std::optional<QString> sourcePath;
    /// "elf" or "map"; empty before the first successful read.
    std::optional<QString> sourceKind;
    std::optional<QString> pendingPath;
    std::optional<QString> pendingKind;
    /// True while the pending read is a comparison baseline, not a current file.
    bool pendingBaseline = false;
    std::shared_ptr<const ElfReport> elf;
    std::shared_ptr<const MapReport> map;
    std::optional<QString> baselinePath;
    std::optional<QString> baselineKind;
    std::shared_ptr<const ElfReport> baselineElf;
    std::shared_ptr<const MapReport> baselineMap;
    /// The comparison of `baseline*` against the current report, when both exist.
    std::shared_ptr<const FirmwareDiff> diff;
    std::optional<QString> error;
};

} // namespace egt::firmware

Q_DECLARE_METATYPE(egt::firmware::FirmwareSnapshot)
