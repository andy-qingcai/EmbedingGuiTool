#pragma once

#include <QHash>
#include <QList>
#include <QString>
#include <QtGlobal>

#include <cstddef>

namespace egt::plot {

/// Stable identity of one series inside a source. Names are deliberately not
/// part of the identity: two sources may both publish a series called
/// "temperature" and they remain distinct entries.
struct SeriesKey {
    QString sourceId;
    int localIndex = 0;
};

inline bool operator==(const SeriesKey &lhs, const SeriesKey &rhs) noexcept
{
    return lhs.localIndex == rhs.localIndex && lhs.sourceId == rhs.sourceId;
}

inline bool operator!=(const SeriesKey &lhs, const SeriesKey &rhs) noexcept
{
    return !(lhs == rhs);
}

inline size_t qHash(const SeriesKey &key, size_t seed = 0) noexcept
{
    return qHashMulti(seed, key.sourceId, key.localIndex);
}

/// Display metadata of one allocated slot. `colorIndex` is a palette index, not
/// a color: the domain never depends on QtGui. `active` turns false when the
/// owning source is removed; the entry and its slot are retained until an
/// explicit release, so chart data indexed by slot stays valid.
struct SeriesMeta {
    int slot = -1;
    QString sourceId;
    int localIndex = 0;
    QString name;
    bool visible = true;
    int colorIndex = 0;
    double gain = 1.0;
    double offset = 0.0;
    bool active = false;
};

/// Owns series identity and display metadata independently of any widget.
///
/// A series is identified by `(sourceId, localSeriesIndex)`. `slotFor` assigns
/// a stable global slot that the chart can use to index one SeriesBuffer; a
/// slot never changes its key while it is allocated. The catalog is not fixed
/// at the eight slots of the first chart: the bound is configurable (default
/// 32), and slot numbers are allocated on demand.
///
/// Removal policy (no implicit compaction, no silent renumbering):
/// - `removeSource` marks the source's slots inactive. Chart data indexed by
///   those slot numbers is untouched, and `find`/`meta` keep answering. Calling
///   `slotFor` again for the same `(sourceId, localIndex)` reactivates the same
///   slot and preserves name, visibility, color and transform.
/// - Inactive slots are never handed to a different series implicitly, not even
///   when the catalog is full. `slotFor` returns `kInvalidSlot` instead.
/// - `removeSlot` is the explicit release: it drops the entry's metadata and
///   the slot may be reused by any later key. Callers must discard the chart
///   data for that slot first.
/// - `clear` drops everything and restarts allocation at slot 0.
///
/// Threading: a plain GUI-thread-owned value object. It performs no I/O, takes
/// no locks and knows nothing about widgets, colors or painting. Do not call it
/// from a worker thread.
class SeriesCatalog {
public:
    static constexpr int kInvalidSlot = -1;
    static constexpr int kDefaultMaxSlots = 32;

    /// Values below 1 are raised to 1.
    explicit SeriesCatalog(int maxSlots = kDefaultMaxSlots);

    int maxSlots() const;
    /// Number of allocated entries, including inactive ones.
    int size() const;
    int activeCount() const;
    bool isEmpty() const;
    /// True when neither a released slot nor an unused slot number is left.
    bool isFull() const;

    /// Return the stable slot for a key, allocating one if needed.
    ///
    /// An existing key (active or inactive) is reactivated and keeps its
    /// metadata. A new key first takes the lowest explicitly released slot,
    /// then the next unused slot number. Returns `kInvalidSlot` for a negative
    /// local index or when the catalog is full. `name` is only stored on first
    /// allocation; use `setName` to rename an allocated slot.
    int slotFor(const QString &sourceId, int localIndex,
                const QString &name = QString());

    /// Slot of an allocated key, active or inactive; `kInvalidSlot` if absent.
    int find(const QString &sourceId, int localIndex) const;
    bool contains(const QString &sourceId, int localIndex) const;
    bool isActive(int slot) const;

    /// Copy of one entry. Unknown/released slots return a default SeriesMeta
    /// with slot == kInvalidSlot and active == false.
    SeriesMeta meta(int slot) const;
    /// Every allocated entry in ascending slot order, inactive ones included.
    /// Named `allSlots` because `slots` is a Qt keyword macro.
    QList<SeriesMeta> allSlots() const;
    QList<SeriesMeta> slotsForSource(const QString &sourceId) const;

    bool setVisible(int slot, bool visible);
    bool setColorIndex(int slot, int colorIndex);
    bool setTransform(int slot, double gain, double offset);
    bool setName(int slot, const QString &name);

    /// Explicitly release one slot so it can be reused. Returns false for an
    /// unknown slot. Inactive slots can also be released this way.
    bool removeSlot(int slot);
    /// Mark every slot of `sourceId` inactive without renumbering. Returns the
    /// number of slots that changed from active to inactive.
    int removeSource(const QString &sourceId);
    /// Drop every entry and restart allocation at slot 0.
    void clear();

private:
    int m_maxSlots;
    int m_nextSlot = 0;
    QHash<SeriesKey, int> m_slotByKey;
    QHash<int, SeriesMeta> m_metas;
    /// Released slot numbers, kept ascending; the lowest is reused first.
    QList<int> m_released;
};

} // namespace egt::plot
