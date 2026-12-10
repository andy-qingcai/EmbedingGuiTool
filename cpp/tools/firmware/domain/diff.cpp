#include "tools/firmware/domain/diff.h"

#include "tools/firmware/domain/errors.h"

#include <QMap>
#include <QSet>
#include <QStringList>

#include <algorithm>

namespace egt::firmware {
namespace {

constexpr quint64 kShfWrite = 0x1;
constexpr quint64 kShfExec = 0x4;
constexpr quint32 kShtNobits = 8;
constexpr quint32 kShnUndef = 0;

//: GNU ld's placeholder region when no MEMORY command was used.
const QString kDefaultRegion = QStringLiteral("*default*");

DeltaStatus signStatus(qint64 delta)
{
    if (delta > 0) {
        return DeltaStatus::Grown;
    }
    if (delta < 0) {
        return DeltaStatus::Shrunk;
    }
    return DeltaStatus::Same;
}

/// Merge duplicate names by keeping the largest known size (never summing).
QMap<QString, std::optional<quint64>> mergeSizes(
    const QList<std::pair<QString, std::optional<quint64>>> &pairs)
{
    QMap<QString, std::optional<quint64>> merged;
    for (const auto &[name, size] : pairs) {
        const auto it = merged.find(name);
        if (it == merged.end()) {
            merged.insert(name, size);
            continue;
        }
        if (!it.value().has_value()) {
            it.value() = size;
        } else if (size && *size > *it.value()) {
            it.value() = size;
        }
    }
    return merged;
}

QMap<QString, quint64> elfSectionSizes(const ElfReport &report)
{
    QMap<QString, quint64> sizes;
    for (const ElfSection &section : report.sections) {
        if (section.name.isEmpty() || section.size == 0) {
            continue;
        }
        sizes[section.name] += section.size;
    }
    return sizes;
}

QMap<QString, std::optional<quint64>> elfSymbolSizes(const ElfReport &report)
{
    QList<std::pair<QString, std::optional<quint64>>> pairs;
    pairs.reserve(report.symbols.size());
    for (const ElfSymbol &symbol : report.symbols) {
        if (symbol.name.isEmpty() || symbol.sectionIndex == kShnUndef) {
            continue;
        }
        pairs.append({symbol.name, symbol.size});
    }
    return mergeSizes(pairs);
}

QMap<QString, quint64> mapSectionSizes(const MapReport &report)
{
    QMap<QString, quint64> sizes;
    for (const MapSection &section : report.sections) {
        if (section.size == 0) {
            continue;
        }
        sizes[section.name] += section.size;
    }
    return sizes;
}

QMap<QString, std::optional<quint64>> mapSymbolSizes(const MapReport &report)
{
    QList<std::pair<QString, std::optional<quint64>>> pairs;
    pairs.reserve(report.symbols.size());
    for (const MapSymbol &symbol : report.symbols) {
        if (symbol.name.isEmpty()) {
            continue;
        }
        pairs.append({symbol.name, symbol.size});
    }
    return mergeSizes(pairs);
}

SectionDelta makeSectionDelta(const QString &name,
                              quint64 baseline,
                              quint64 current,
                              bool inBaseline,
                              bool inCurrent)
{
    SectionDelta row;
    row.name = name;
    if (inBaseline && !inCurrent) {
        row.baselineSize = baseline;
        row.currentSize = 0;
        row.delta = -static_cast<qint64>(baseline);
        row.status = DeltaStatus::Removed;
        return row;
    }
    if (!inBaseline && inCurrent) {
        row.baselineSize = 0;
        row.currentSize = current;
        row.delta = static_cast<qint64>(current);
        row.status = DeltaStatus::Added;
        return row;
    }
    row.baselineSize = baseline;
    row.currentSize = current;
    row.delta = static_cast<qint64>(current) - static_cast<qint64>(baseline);
    row.status = signStatus(row.delta);
    return row;
}

QList<SectionDelta> sectionDeltas(const QMap<QString, quint64> &baseline,
                                  const QMap<QString, quint64> &current)
{
    QSet<QString> names;
    for (auto it = baseline.constBegin(); it != baseline.constEnd(); ++it) {
        names.insert(it.key());
    }
    for (auto it = current.constBegin(); it != current.constEnd(); ++it) {
        names.insert(it.key());
    }
    QStringList ordered = names.values();
    std::sort(ordered.begin(), ordered.end());

    QList<SectionDelta> rows;
    rows.reserve(ordered.size());
    for (const QString &name : ordered) {
        const bool inBaseline = baseline.contains(name);
        const bool inCurrent = current.contains(name);
        rows.append(makeSectionDelta(name,
                                     baseline.value(name, 0),
                                     current.value(name, 0),
                                     inBaseline,
                                     inCurrent));
    }
    std::stable_sort(rows.begin(), rows.end(), [](const SectionDelta &a, const SectionDelta &b) {
        const qint64 aAbs = a.delta < 0 ? -a.delta : a.delta;
        const qint64 bAbs = b.delta < 0 ? -b.delta : b.delta;
        if (aAbs != bAbs) {
            return aAbs > bAbs;
        }
        return a.name < b.name;
    });
    return rows;
}

SymbolDelta makeSymbolDelta(const QString &name,
                            std::optional<quint64> baseline,
                            std::optional<quint64> current,
                            bool inBaseline,
                            bool inCurrent)
{
    SymbolDelta row;
    row.name = name;
    if (!inBaseline) {
        const std::optional<quint64> size = current;
        row.baselineSize = size ? std::optional<quint64>(0) : std::nullopt;
        row.currentSize = size;
        row.delta = size ? std::optional<qint64>(static_cast<qint64>(*size)) : std::nullopt;
        row.status = DeltaStatus::Added;
        return row;
    }
    if (!inCurrent) {
        const std::optional<quint64> size = baseline;
        row.baselineSize = size;
        row.currentSize = size ? std::optional<quint64>(0) : std::nullopt;
        row.delta = size ? std::optional<qint64>(-static_cast<qint64>(*size)) : std::nullopt;
        row.status = DeltaStatus::Removed;
        return row;
    }
    row.baselineSize = baseline;
    row.currentSize = current;
    if (!baseline.has_value() || !current.has_value()) {
        // Present on both sides, but at least one side has no printed size:
        // presence unchanged, growth unknown.
        row.delta = std::nullopt;
        row.status = DeltaStatus::Same;
        return row;
    }
    const qint64 delta = static_cast<qint64>(*current) - static_cast<qint64>(*baseline);
    row.delta = delta;
    row.status = signStatus(delta);
    return row;
}

QList<SymbolDelta> symbolDeltas(const QMap<QString, std::optional<quint64>> &baseline,
                                const QMap<QString, std::optional<quint64>> &current)
{
    QSet<QString> names;
    for (auto it = baseline.constBegin(); it != baseline.constEnd(); ++it) {
        names.insert(it.key());
    }
    for (auto it = current.constBegin(); it != current.constEnd(); ++it) {
        names.insert(it.key());
    }

    QList<SymbolDelta> rows;
    rows.reserve(names.size());
    for (const QString &name : names) {
        const bool inBaseline = baseline.contains(name);
        const bool inCurrent = current.contains(name);
        rows.append(makeSymbolDelta(name,
                                    baseline.value(name),
                                    current.value(name),
                                    inBaseline,
                                    inCurrent));
    }
    std::stable_sort(rows.begin(), rows.end(), [](const SymbolDelta &a, const SymbolDelta &b) {
        const bool aUnknown = !a.delta.has_value();
        const bool bUnknown = !b.delta.has_value();
        if (aUnknown != bUnknown) {
            return !aUnknown;
        }
        const qint64 aAbs = a.delta ? (*a.delta < 0 ? -*a.delta : *a.delta) : 0;
        const qint64 bAbs = b.delta ? (*b.delta < 0 ? -*b.delta : *b.delta) : 0;
        if (aAbs != bAbs) {
            return aAbs > bAbs;
        }
        return a.name < b.name;
    });
    return rows;
}

SymbolCounts countSymbols(const QList<SymbolDelta> &symbols)
{
    SymbolCounts counts;
    for (const SymbolDelta &symbol : symbols) {
        switch (symbol.status) {
        case DeltaStatus::Added:
            counts.added += 1;
            break;
        case DeltaStatus::Removed:
            counts.removed += 1;
            break;
        case DeltaStatus::Grown:
            counts.grown += 1;
            break;
        case DeltaStatus::Shrunk:
            counts.shrunk += 1;
            break;
        case DeltaStatus::Same:
            counts.same += 1;
            break;
        }
    }
    return counts;
}

QList<SymbolDelta> topGrowth(const QList<SymbolDelta> &symbols)
{
    QList<SymbolDelta> grown;
    for (const SymbolDelta &symbol : symbols) {
        if (symbol.delta && *symbol.delta > 0) {
            grown.append(symbol);
        }
    }
    std::stable_sort(grown.begin(), grown.end(), [](const SymbolDelta &a, const SymbolDelta &b) {
        const qint64 aDelta = a.delta.value_or(0);
        const qint64 bDelta = b.delta.value_or(0);
        if (aDelta != bDelta) {
            return aDelta > bDelta;
        }
        return a.name < b.name;
    });
    if (grown.size() > kTopSymbols) {
        grown = grown.mid(0, kTopSymbols);
    }
    return grown;
}

QList<TotalDelta> elfTotals(const ElfReport &baseline, const ElfReport &current)
{
    auto code = [](const ElfReport &report) {
        quint64 total = 0;
        for (const ElfSection &section : report.sections) {
            if ((section.flags & kShfExec) != 0) {
                total += section.size;
            }
        }
        return total;
    };
    auto data = [](const ElfReport &report) {
        quint64 total = 0;
        for (const ElfSection &section : report.sections) {
            if ((section.flags & kShfWrite) != 0 && section.type != kShtNobits) {
                total += section.size;
            }
        }
        return total;
    };
    auto bss = [](const ElfReport &report) {
        quint64 total = 0;
        for (const ElfSection &section : report.sections) {
            if (section.type == kShtNobits) {
                total += section.size;
            }
        }
        return total;
    };

    struct Spec {
        const char *name;
        quint64 (*getter)(const ElfReport &);
    };
    const Spec specs[] = {
        {"alloc", [](const ElfReport &report) { return report.allocBytes; }},
        {"code", code},
        {"data", data},
        {"bss", bss},
    };
    QList<TotalDelta> totals;
    totals.reserve(4);
    for (const Spec &spec : specs) {
        TotalDelta row;
        row.name = QString::fromLatin1(spec.name);
        row.baseline = spec.getter(baseline);
        row.current = spec.getter(current);
        row.delta = static_cast<qint64>(row.current) - static_cast<qint64>(row.baseline);
        totals.append(row);
    }
    return totals;
}

quint64 regionUsed(const MapReport &report, const QString &name)
{
    const MemoryRegion *region = nullptr;
    for (const MemoryRegion &item : report.regions) {
        if (item.name == name) {
            region = &item;
            break;
        }
    }
    if (region == nullptr || region->length == 0) {
        return 0;
    }
    quint64 total = 0;
    for (const MapSection &section : report.sections) {
        if (section.size == 0 || section.address < region->origin) {
            continue;
        }
        if (section.address - region->origin < region->length) {
            total += section.size;
        }
    }
    return total;
}

QList<TotalDelta> mapTotals(const MapReport &baseline, const MapReport &current)
{
    QList<TotalDelta> totals;
    TotalDelta total;
    total.name = QStringLiteral("total");
    total.baseline = baseline.totalSectionSize;
    total.current = current.totalSectionSize;
    total.delta = static_cast<qint64>(total.current) - static_cast<qint64>(total.baseline);
    totals.append(total);

    QStringList names;
    for (const MapReport *report : {&baseline, &current}) {
        for (const MemoryRegion &region : report->regions) {
            if (region.name == kDefaultRegion || names.contains(region.name)) {
                continue;
            }
            names.append(region.name);
        }
    }
    for (const QString &name : names) {
        TotalDelta row;
        row.name = name;
        row.baseline = regionUsed(baseline, name);
        row.current = regionUsed(current, name);
        row.delta = static_cast<qint64>(row.current) - static_cast<qint64>(row.baseline);
        totals.append(row);
    }
    return totals;
}

} // namespace

QString deltaStatusName(DeltaStatus status)
{
    switch (status) {
    case DeltaStatus::Added:
        return QStringLiteral("added");
    case DeltaStatus::Removed:
        return QStringLiteral("removed");
    case DeltaStatus::Grown:
        return QStringLiteral("grown");
    case DeltaStatus::Shrunk:
        return QStringLiteral("shrunk");
    case DeltaStatus::Same:
        return QStringLiteral("same");
    }
    return QStringLiteral("same");
}

FirmwareDiff compareElf(const ElfReport &baseline, const ElfReport &current)
{
    FirmwareDiff diff;
    diff.kind = QStringLiteral("elf");
    diff.sections = sectionDeltas(elfSectionSizes(baseline), elfSectionSizes(current));
    diff.symbols = symbolDeltas(elfSymbolSizes(baseline), elfSymbolSizes(current));
    diff.summary.kind = diff.kind;
    diff.summary.baselinePath = baseline.path;
    diff.summary.currentPath = current.path;
    diff.summary.totals = elfTotals(baseline, current);
    diff.summary.symbolCounts = countSymbols(diff.symbols);
    diff.summary.topGrowth = topGrowth(diff.symbols);
    return diff;
}

FirmwareDiff compareMap(const MapReport &baseline, const MapReport &current)
{
    FirmwareDiff diff;
    diff.kind = QStringLiteral("map");
    diff.sections = sectionDeltas(mapSectionSizes(baseline), mapSectionSizes(current));
    diff.symbols = symbolDeltas(mapSymbolSizes(baseline), mapSymbolSizes(current));
    diff.summary.kind = diff.kind;
    diff.summary.baselinePath = baseline.path;
    diff.summary.currentPath = current.path;
    diff.summary.totals = mapTotals(baseline, current);
    diff.summary.symbolCounts = countSymbols(diff.symbols);
    diff.summary.topGrowth = topGrowth(diff.symbols);
    return diff;
}

FirmwareDiff compareReports(const ElfReport &baseline, const ElfReport &current)
{
    return compareElf(baseline, current);
}

FirmwareDiff compareReports(const MapReport &baseline, const MapReport &current)
{
    return compareMap(baseline, current);
}

FirmwareDiff compareReports(const ElfReport &, const MapReport &)
{
    throw DiffError(QStringLiteral("只能比较同类型的报告：基线是 ELF，当前是 MAP"));
}

FirmwareDiff compareReports(const MapReport &, const ElfReport &)
{
    throw DiffError(QStringLiteral("只能比较同类型的报告：基线是 MAP，当前是 ELF"));
}

} // namespace egt::firmware
