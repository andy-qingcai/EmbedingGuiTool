#include "tools/fwmerge/domain/image.h"

#include "tools/fwmerge/domain/errors.h"

#include <QString>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <utility>

namespace egt::fwmerge {
namespace {

constexpr quint64 kAddressSpace = quint64(1) << 32;

QString hexAddress(quint32 address)
{
    return QStringLiteral("0x%1").arg(
        QString::number(address, 16).toUpper().rightJustified(8, QLatin1Char('0')));
}

/// Forward cursor over sorted, coalesced ranges. `start()` is the current
/// address (inside the current chunk), `end()` the chunk's exclusive end.
class RangeCursor {
public:
    explicit RangeCursor(const QList<ImageRange> &ranges)
        : m_ranges(ranges)
    {
    }

    bool atEnd() const { return m_index >= m_ranges.size(); }

    quint64 start() const
    {
        return quint64(m_ranges.at(m_index).address) + quint64(m_offset);
    }

    quint64 end() const
    {
        return quint64(m_ranges.at(m_index).address) + quint64(m_ranges.at(m_index).data.size());
    }

    quint8 byte() const { return quint8(uchar(m_ranges.at(m_index).data.at(m_offset))); }

    /// Move to `position`, which must not be before the current position. Stops
    /// at the start of the chunk that covers or follows it.
    void skipTo(quint64 position)
    {
        while (!atEnd() && end() <= position) {
            ++m_index;
            m_offset = 0;
        }
        if (!atEnd()) {
            const quint64 chunkStart = quint64(m_ranges.at(m_index).address);
            if (position >= chunkStart) {
                const quint64 offset = position - chunkStart;
                if (offset > quint64(m_offset)) {
                    m_offset = qsizetype(offset);
                }
            }
        }
    }

    void advanceOne()
    {
        ++m_offset;
        if (m_offset >= m_ranges.at(m_index).data.size()) {
            ++m_index;
            m_offset = 0;
        }
    }

    void skipRange()
    {
        ++m_index;
        m_offset = 0;
    }

    /// Copy `length` bytes starting at the cursor without moving it.
    QByteArray slice(qsizetype length) const
    {
        QByteArray out;
        if (length <= 0) {
            return out;
        }
        out.reserve(length);
        qsizetype left = length;
        int index = m_index;
        qsizetype offset = m_offset;
        while (left > 0 && index < m_ranges.size()) {
            const QByteArray &data = m_ranges.at(index).data;
            const qsizetype take = std::min<qsizetype>(left, data.size() - offset);
            out.append(data.constData() + offset, take);
            left -= take;
            ++index;
            offset = 0;
        }
        return out;
    }

private:
    const QList<ImageRange> &m_ranges;
    int m_index = 0;
    qsizetype m_offset = 0;
};

QByteArray previewOf(const RangeCursor &cursor, quint64 length)
{
    return cursor.slice(qsizetype(std::min<quint64>(length, quint64(kPreviewBytes))));
}

void appendPreview(QByteArray &preview, quint8 value)
{
    if (preview.size() < kPreviewBytes) {
        preview.append(char(value));
    }
}

} // namespace

std::optional<quint32> SparseImage::firstAddress() const
{
    if (m_chunks.empty()) {
        return std::nullopt;
    }
    return m_chunks.begin()->first;
}

std::optional<quint32> SparseImage::lastAddress() const
{
    if (m_chunks.empty()) {
        return std::nullopt;
    }
    const auto last = std::prev(m_chunks.end());
    const quint64 end = quint64(last->first) + quint64(last->second.size());
    return quint32(end - 1);
}

quint64 SparseImage::span() const
{
    const auto first = firstAddress();
    const auto last = lastAddress();
    if (!first || !last) {
        return 0;
    }
    return quint64(*last) - quint64(*first) + 1;
}

bool SparseImage::hasAddress(quint32 address) const
{
    auto it = m_chunks.upper_bound(address);
    if (it == m_chunks.begin()) {
        return false;
    }
    --it;
    return quint64(address) < quint64(it->first) + quint64(it->second.size());
}

std::optional<quint8> SparseImage::byteAt(quint32 address) const
{
    auto it = m_chunks.upper_bound(address);
    if (it == m_chunks.begin()) {
        return std::nullopt;
    }
    --it;
    const quint64 offset = quint64(address) - quint64(it->first);
    if (offset >= quint64(it->second.size())) {
        return std::nullopt;
    }
    return quint8(uchar(it->second.at(qsizetype(offset))));
}

QList<ImageRange> SparseImage::ranges() const
{
    QList<ImageRange> out;
    out.reserve(int(m_chunks.size()));
    for (const auto &entry : m_chunks) {
        out.append(ImageRange{entry.first, entry.second});
    }
    return out;
}

void SparseImage::insert(quint32 address, const QByteArray &data)
{
    if (data.isEmpty()) {
        return;
    }
    const quint64 start = quint64(address);
    const quint64 end = start + quint64(data.size());
    if (end > kAddressSpace) {
        throw ImageError(QStringLiteral("数据地址超出 32 位地址范围：0x%1 + %2 字节")
                             .arg(QString::number(address, 16).toUpper())
                             .arg(data.size()));
    }

    auto first = m_chunks.upper_bound(address);
    if (first != m_chunks.begin()) {
        const auto previous = std::prev(first);
        if (quint64(previous->first) + quint64(previous->second.size()) >= start) {
            first = previous;
        }
    }

    quint64 mergedStart = start;
    quint64 mergedEnd = end;
    auto last = first;
    while (last != m_chunks.end() && quint64(last->first) <= mergedEnd) {
        mergedStart = std::min(mergedStart, quint64(last->first));
        mergedEnd = std::max(mergedEnd, quint64(last->first) + quint64(last->second.size()));
        ++last;
    }

    quint64 overlap = 0;
    for (auto it = first; it != last; ++it) {
        const quint64 chunkStart = quint64(it->first);
        const quint64 chunkEnd = chunkStart + quint64(it->second.size());
        const quint64 low = std::max(chunkStart, start);
        const quint64 high = std::min(chunkEnd, end);
        if (high > low) {
            overlap += high - low;
        }
    }
    const quint64 newByteCount = m_byteCount - overlap + quint64(data.size());
    if (newByteCount > kMaxImageBytes) {
        throw ImageError(QStringLiteral("镜像超过 %1 MiB 上限（合并后 %2 字节）")
                             .arg(kMaxImageBytes >> 20)
                             .arg(newByteCount));
    }

    const int removed = int(std::distance(first, last));
    const int newChunkCount = int(m_chunks.size()) - removed + 1;
    if (newChunkCount > kMaxImageChunks) {
        throw ImageError(QStringLiteral("镜像区间过多：超过 %1 个上限").arg(kMaxImageChunks));
    }

    // Every byte of [mergedStart, mergedEnd) is covered: touching chunks are
    // coalesced and the loop only stops at a chunk that starts after mergedEnd.
    QByteArray merged;
    merged.resize(qsizetype(mergedEnd - mergedStart));
    for (auto it = first; it != last; ++it) {
        const qsizetype offset = qsizetype(quint64(it->first) - mergedStart);
        std::memcpy(merged.data() + offset, it->second.constData(), size_t(it->second.size()));
    }
    std::memcpy(merged.data() + qsizetype(start - mergedStart), data.constData(),
                size_t(data.size()));

    m_chunks.erase(first, last);
    m_chunks.emplace(quint32(mergedStart), std::move(merged));
    m_byteCount = newByteCount;
}

void SparseImage::append(const SparseImage &other)
{
    if (other.isEmpty()) {
        return;
    }
    if (isEmpty()) {
        *this = other;
        return;
    }
    const quint32 last = *lastAddress();
    const quint64 base = quint64(last) + 1;
    const quint32 otherFirst = *other.firstAddress();
    for (const ImageRange &range : other.ranges()) {
        const quint64 address = base + (quint64(range.address) - quint64(otherFirst));
        if (address >= kAddressSpace) {
            throw ImageError(QStringLiteral("追加镜像超出 32 位地址范围"));
        }
        insert(quint32(address), range.data);
    }
}

void SparseImage::clear()
{
    m_chunks.clear();
    m_byteCount = 0;
}

bool SparseImage::operator==(const SparseImage &other) const
{
    if (m_byteCount != other.m_byteCount) {
        return false;
    }
    if (m_chunks.size() != other.m_chunks.size()) {
        return false;
    }
    return std::equal(m_chunks.begin(), m_chunks.end(), other.m_chunks.begin(),
                      [](const auto &left, const auto &right) {
                          return left.first == right.first && left.second == right.second;
                      });
}

MergeResult mergeImages(const SparseImage &left,
                        const SparseImage &right,
                        MergePolicy policy)
{
    MergeResult result;
    result.stats.leftBytes = left.byteCount();
    result.stats.rightBytes = right.byteCount();

    const QList<ImageRange> leftRanges = left.ranges();
    const QList<ImageRange> rightRanges = right.ranges();
    RangeCursor a(leftRanges);
    RangeCursor b(rightRanges);

    const auto pushConflict = [&result](quint64 start, quint64 length,
                                        const QByteArray &leftPreview,
                                        const QByteArray &rightPreview) {
        result.stats.conflictRangeCount += 1;
        if (result.conflicts.size() < kMaxRangeRows) {
            ConflictRange conflict;
            conflict.address = quint32(start);
            conflict.length = length;
            conflict.leftPreview = leftPreview;
            conflict.rightPreview = rightPreview;
            result.conflicts.append(conflict);
        } else {
            result.stats.conflictsTruncated = true;
        }
    };

    while (!a.atEnd() && !b.atEnd()) {
        if (a.end() <= b.start()) {
            a.skipRange();
            continue;
        }
        if (b.end() <= a.start()) {
            b.skipRange();
            continue;
        }
        const quint64 start = std::max(a.start(), b.start());
        const quint64 end = std::min(a.end(), b.end());
        a.skipTo(start);
        b.skipTo(start);

        bool inConflict = false;
        quint64 conflictStart = 0;
        quint64 conflictLength = 0;
        QByteArray leftPreview;
        QByteArray rightPreview;
        const auto closeConflict = [&]() {
            if (!inConflict) {
                return;
            }
            pushConflict(conflictStart, conflictLength, leftPreview, rightPreview);
            inConflict = false;
            conflictLength = 0;
            leftPreview.clear();
            rightPreview.clear();
        };

        for (quint64 position = start; position < end; ++position) {
            const quint8 leftByte = a.byte();
            const quint8 rightByte = b.byte();
            result.stats.overlapBytes += 1;
            if (leftByte == rightByte) {
                result.stats.identicalBytes += 1;
                closeConflict();
            } else {
                result.stats.conflictBytes += 1;
                if (!inConflict) {
                    inConflict = true;
                    conflictStart = position;
                    conflictLength = 0;
                }
                conflictLength += 1;
                appendPreview(leftPreview, leftByte);
                appendPreview(rightPreview, rightByte);
            }
            a.advanceOne();
            b.advanceOne();
        }
        closeConflict();
    }

    result.stats.leftOnlyBytes = result.stats.leftBytes - result.stats.overlapBytes;
    result.stats.rightOnlyBytes = result.stats.rightBytes - result.stats.overlapBytes;

    if (policy == MergePolicy::RejectOnConflict && result.stats.conflictBytes != 0) {
        if (!result.conflicts.isEmpty()) {
            const ConflictRange &first = result.conflicts.first();
            throw ImageError(QStringLiteral("两个镜像在 %1 起有 %2 字节冲突，已按“冲突则拒绝”停止合并")
                                 .arg(hexAddress(first.address))
                                 .arg(result.stats.conflictBytes));
        }
        throw ImageError(QStringLiteral("两个镜像存在 %1 字节冲突，已按“冲突则拒绝”停止合并")
                             .arg(result.stats.conflictBytes));
    }

    result.merged = left;
    if (policy == MergePolicy::KeepLeft) {
        // Only addresses that exist solely in `right` are added; overlap bytes
        // stay as they are in `left`.
        RangeCursor leftCursor(leftRanges);
        RangeCursor rightCursor(rightRanges);
        while (!rightCursor.atEnd()) {
            const quint64 rightStart = rightCursor.start();
            const quint64 rightEnd = rightCursor.end();
            quint64 position = rightStart;
            leftCursor.skipTo(position);
            while (position < rightEnd) {
                rightCursor.skipTo(position);
                if (leftCursor.atEnd() || leftCursor.start() >= rightEnd) {
                    result.merged.insert(quint32(position),
                                         rightCursor.slice(qsizetype(rightEnd - position)));
                    break;
                }
                if (leftCursor.start() > position) {
                    const quint64 stop = std::min<quint64>(leftCursor.start(), rightEnd);
                    result.merged.insert(quint32(position),
                                         rightCursor.slice(qsizetype(stop - position)));
                    position = stop;
                    continue;
                }
                position = std::min<quint64>(leftCursor.end(), rightEnd);
                leftCursor.skipTo(position);
            }
            rightCursor.skipRange();
        }
    } else {
        for (const ImageRange &range : rightRanges) {
            result.merged.insert(range.address, range.data);
        }
    }
    result.stats.mergedBytes = result.merged.byteCount();
    return result;
}

ImageComparison compareImages(const SparseImage &left, const SparseImage &right)
{
    ImageComparison result;
    result.stats.leftBytes = left.byteCount();
    result.stats.rightBytes = right.byteCount();

    const QList<ImageRange> leftRanges = left.ranges();
    const QList<ImageRange> rightRanges = right.ranges();
    RangeCursor a(leftRanges);
    RangeCursor b(rightRanges);

    const auto pushRange = [&result](DiffKind kind, quint64 start, quint64 length,
                                     const QByteArray &leftPreview,
                                     const QByteArray &rightPreview) {
        result.stats.rangeCount += 1;
        if (result.ranges.size() < kMaxRangeRows) {
            DiffRange range;
            range.kind = kind;
            range.address = quint32(start);
            range.length = length;
            range.leftPreview = leftPreview;
            range.rightPreview = rightPreview;
            result.ranges.append(range);
        } else {
            result.stats.rangesTruncated = true;
        }
    };

    while (!a.atEnd() || !b.atEnd()) {
        if (a.atEnd()) {
            const quint64 length = b.end() - b.start();
            result.stats.addedBytes += length;
            pushRange(DiffKind::Added, b.start(), length, QByteArray(), previewOf(b, length));
            b.skipRange();
            continue;
        }
        if (b.atEnd()) {
            const quint64 length = a.end() - a.start();
            result.stats.removedBytes += length;
            pushRange(DiffKind::Removed, a.start(), length, previewOf(a, length), QByteArray());
            a.skipRange();
            continue;
        }
        if (a.end() <= b.start()) {
            const quint64 length = a.end() - a.start();
            result.stats.removedBytes += length;
            pushRange(DiffKind::Removed, a.start(), length, previewOf(a, length), QByteArray());
            a.skipRange();
            continue;
        }
        if (b.end() <= a.start()) {
            const quint64 length = b.end() - b.start();
            result.stats.addedBytes += length;
            pushRange(DiffKind::Added, b.start(), length, QByteArray(), previewOf(b, length));
            b.skipRange();
            continue;
        }

        // A range may start before the other one: its leading bytes are
        // one-sided and must be reported before the overlap is compared.
        if (a.start() < b.start()) {
            const quint64 stop = std::min<quint64>(a.end(), b.start());
            const quint64 length = stop - a.start();
            result.stats.removedBytes += length;
            pushRange(DiffKind::Removed, a.start(), length, previewOf(a, length), QByteArray());
            a.skipTo(stop);
            continue;
        }
        if (b.start() < a.start()) {
            const quint64 stop = std::min<quint64>(b.end(), a.start());
            const quint64 length = stop - b.start();
            result.stats.addedBytes += length;
            pushRange(DiffKind::Added, b.start(), length, QByteArray(), previewOf(b, length));
            b.skipTo(stop);
            continue;
        }

        const quint64 start = a.start();
        const quint64 end = std::min(a.end(), b.end());

        bool inChange = false;
        quint64 changeStart = 0;
        quint64 changeLength = 0;
        QByteArray leftPreview;
        QByteArray rightPreview;
        const auto closeChange = [&]() {
            if (!inChange) {
                return;
            }
            pushRange(DiffKind::Changed, changeStart, changeLength, leftPreview, rightPreview);
            inChange = false;
            changeLength = 0;
            leftPreview.clear();
            rightPreview.clear();
        };

        for (quint64 position = start; position < end; ++position) {
            const quint8 leftByte = a.byte();
            const quint8 rightByte = b.byte();
            if (leftByte == rightByte) {
                result.stats.sameBytes += 1;
                closeChange();
            } else {
                result.stats.changedBytes += 1;
                if (!inChange) {
                    inChange = true;
                    changeStart = position;
                    changeLength = 0;
                }
                changeLength += 1;
                appendPreview(leftPreview, leftByte);
                appendPreview(rightPreview, rightByte);
            }
            a.advanceOne();
            b.advanceOne();
        }
        closeChange();
    }
    return result;
}

} // namespace egt::fwmerge
