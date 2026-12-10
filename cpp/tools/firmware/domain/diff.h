#pragma once

#include "tools/firmware/domain/report.h"

#include <QList>
#include <QString>

#include <optional>

namespace egt::firmware {

/// Status values of a SectionDelta / SymbolDelta.
enum class DeltaStatus {
    Added,
    Removed,
    Grown,
    Shrunk,
    Same,
};

/// The wire/name form of a status ("added", "removed", "grown", "shrunk", "same").
QString deltaStatusName(DeltaStatus status);

/// One section on both sides of the comparison.
///
/// `status` is Added when the section only exists in the current report
/// (`baselineSize` is then 0), Removed when it only exists in the baseline
/// (`currentSize` is then 0), and Grown / Shrunk / Same otherwise. `delta` is
/// always `currentSize - baselineSize`.
struct SectionDelta {
    QString name;
    quint64 baselineSize = 0;
    quint64 currentSize = 0;
    qint64 delta = 0;
    DeltaStatus status = DeltaStatus::Same;
};

/// One symbol on both sides of the comparison.
///
/// `baselineSize` / `currentSize` are empty when that side's size is unknown
/// (a GNU ld map symbol without a printed size). A symbol absent on one side
/// while the other side's size is known gets 0 there. `delta` is empty
/// whenever a size is unknown; such a symbol is compared for presence only.
struct SymbolDelta {
    QString name;
    std::optional<quint64> baselineSize;
    std::optional<quint64> currentSize;
    std::optional<qint64> delta;
    DeltaStatus status = DeltaStatus::Same;
};

/// A named size total on both sides.
struct TotalDelta {
    QString name;
    quint64 baseline = 0;
    quint64 current = 0;
    qint64 delta = 0;
};

/// How many symbols changed in which way.
struct SymbolCounts {
    int added = 0;
    int removed = 0;
    int grown = 0;
    int shrunk = 0;
    int same = 0;

    int total() const { return added + removed + grown + shrunk + same; }
};

/// The overview rows of a comparison.
struct DiffSummary {
    QString kind;
    QString baselinePath;
    QString currentPath;
    QList<TotalDelta> totals;
    SymbolCounts symbolCounts;
    /// Symbols whose size grew, largest growth first (new symbols included).
    QList<SymbolDelta> topGrowth;
};

/// A complete baseline/current comparison of one report kind.
struct FirmwareDiff {
    QString kind;
    DiffSummary summary;
    QList<SectionDelta> sections;
    QList<SymbolDelta> symbols;
};

/// Compare two ELF reports by section and symbol size.
FirmwareDiff compareElf(const ElfReport &baseline, const ElfReport &current);

/// Compare two GNU ld map reports by section and symbol size.
FirmwareDiff compareMap(const MapReport &baseline, const MapReport &current);

/// Dispatch by type; mixed kinds throw DiffError.
FirmwareDiff compareReports(const ElfReport &baseline, const ElfReport &current);
FirmwareDiff compareReports(const MapReport &baseline, const MapReport &current);
FirmwareDiff compareReports(const ElfReport &baseline, const MapReport &current);
FirmwareDiff compareReports(const MapReport &baseline, const ElfReport &current);

} // namespace egt::firmware
