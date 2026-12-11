#include "tools/plot/domain/SeriesCatalog.h"

#include <algorithm>

namespace egt::plot {

SeriesCatalog::SeriesCatalog(int maxSlots)
    : m_maxSlots(std::max(1, maxSlots))
{
}

int SeriesCatalog::maxSlots() const
{
    return m_maxSlots;
}

int SeriesCatalog::size() const
{
    return static_cast<int>(m_metas.size());
}

int SeriesCatalog::activeCount() const
{
    return static_cast<int>(std::count_if(m_metas.cbegin(), m_metas.cend(),
                                          [](const SeriesMeta &meta) {
                                              return meta.active;
                                          }));
}

bool SeriesCatalog::isEmpty() const
{
    return m_metas.isEmpty();
}

bool SeriesCatalog::isFull() const
{
    return m_released.isEmpty() && m_nextSlot >= m_maxSlots;
}

int SeriesCatalog::slotFor(const QString &sourceId, int localIndex, const QString &name)
{
    if (localIndex < 0) {
        return kInvalidSlot;
    }
    const SeriesKey key{sourceId, localIndex};
    const auto existing = m_slotByKey.constFind(key);
    if (existing != m_slotByKey.cend()) {
        const int slot = existing.value();
        auto meta = m_metas.find(slot);
        if (meta != m_metas.end()) {
            // Reactivation is not reallocation: the slot and every display
            // setting stay exactly where the user left them.
            meta->active = true;
            return slot;
        }
        // Defensive: a stale key without an entry must not hand out a slot.
        m_slotByKey.remove(key);
    }

    int slot = kInvalidSlot;
    if (!m_released.isEmpty()) {
        slot = m_released.takeFirst();
    } else if (m_nextSlot < m_maxSlots) {
        slot = m_nextSlot++;
    } else {
        return kInvalidSlot;
    }

    SeriesMeta meta;
    meta.slot = slot;
    meta.sourceId = sourceId;
    meta.localIndex = localIndex;
    meta.name = name;
    meta.visible = true;
    // Default palette index mirrors the slot; the presentation maps it through
    // its own palette and may override it with setColorIndex.
    meta.colorIndex = slot;
    meta.gain = 1.0;
    meta.offset = 0.0;
    meta.active = true;
    m_metas.insert(slot, meta);
    m_slotByKey.insert(key, slot);
    return slot;
}

int SeriesCatalog::find(const QString &sourceId, int localIndex) const
{
    if (localIndex < 0) {
        return kInvalidSlot;
    }
    return m_slotByKey.value(SeriesKey{sourceId, localIndex}, kInvalidSlot);
}

bool SeriesCatalog::contains(const QString &sourceId, int localIndex) const
{
    return find(sourceId, localIndex) != kInvalidSlot;
}

bool SeriesCatalog::isActive(int slot) const
{
    const auto it = m_metas.constFind(slot);
    return it != m_metas.cend() && it->active;
}

SeriesMeta SeriesCatalog::meta(int slot) const
{
    const auto it = m_metas.constFind(slot);
    return it == m_metas.cend() ? SeriesMeta{} : it.value();
}

QList<SeriesMeta> SeriesCatalog::allSlots() const
{
    QList<int> keys = m_metas.keys();
    std::sort(keys.begin(), keys.end());
    QList<SeriesMeta> result;
    result.reserve(keys.size());
    for (int slot : keys) {
        result.append(m_metas.value(slot));
    }
    return result;
}

QList<SeriesMeta> SeriesCatalog::slotsForSource(const QString &sourceId) const
{
    QList<SeriesMeta> result;
    for (const SeriesMeta &entry : allSlots()) {
        if (entry.sourceId == sourceId) {
            result.append(entry);
        }
    }
    return result;
}

bool SeriesCatalog::setVisible(int slot, bool visible)
{
    auto it = m_metas.find(slot);
    if (it == m_metas.end()) {
        return false;
    }
    it->visible = visible;
    return true;
}

bool SeriesCatalog::setColorIndex(int slot, int colorIndex)
{
    if (colorIndex < 0) {
        return false;
    }
    auto it = m_metas.find(slot);
    if (it == m_metas.end()) {
        return false;
    }
    it->colorIndex = colorIndex;
    return true;
}

bool SeriesCatalog::setTransform(int slot, double gain, double offset)
{
    auto it = m_metas.find(slot);
    if (it == m_metas.end()) {
        return false;
    }
    it->gain = gain;
    it->offset = offset;
    return true;
}

bool SeriesCatalog::setName(int slot, const QString &name)
{
    auto it = m_metas.find(slot);
    if (it == m_metas.end()) {
        return false;
    }
    it->name = name;
    return true;
}

bool SeriesCatalog::removeSlot(int slot)
{
    const auto it = m_metas.find(slot);
    if (it == m_metas.end()) {
        return false;
    }
    m_slotByKey.remove(SeriesKey{it->sourceId, it->localIndex});
    m_metas.erase(it);
    const auto at = std::lower_bound(m_released.begin(), m_released.end(), slot);
    m_released.insert(at, slot);
    return true;
}

int SeriesCatalog::removeSource(const QString &sourceId)
{
    int deactivated = 0;
    for (auto it = m_metas.begin(); it != m_metas.end(); ++it) {
        if (it->sourceId != sourceId || !it->active) {
            continue;
        }
        it->active = false;
        ++deactivated;
    }
    return deactivated;
}

void SeriesCatalog::clear()
{
    m_metas.clear();
    m_slotByKey.clear();
    m_released.clear();
    m_nextSlot = 0;
}

} // namespace egt::plot
