#pragma once

#include <QByteArray>
#include <QList>

#include <cstdint>
#include <map>
#include <optional>

namespace egt::fwmerge {

/// Upper bound of one image (distinct bytes after merging), 64 MiB.
inline constexpr quint64 kMaxImageBytes = 64ull << 20;
/// Upper bound of the disjoint chunks one image may hold. A HEX file with
/// alternating one-byte records would otherwise create millions of chunks.
inline constexpr int kMaxImageChunks = 1'000'000;
/// Upper bound of Intel HEX records read from one file. A full 64 MiB image
/// written as 16-byte data records needs about 4.2 million records, so the
/// bound leaves room for the writer's own output.
inline constexpr int kMaxIntelHexRecords = 8'000'000;
/// Upper bound of rows a diff/conflict table keeps for the pane. Counts are
/// still complete; only the list is truncated.
inline constexpr int kMaxRangeRows = 50'000;
/// How many leading bytes a conflict/diff preview keeps.
inline constexpr int kPreviewBytes = 8;

/// A contiguous run of bytes at one address. Ranges are sorted and coalesced
/// (two ranges never touch) inside a SparseImage.
struct ImageRange {
    quint32 address = 0;
    QByteArray data;

    quint64 length() const { return quint64(data.size()); }
    /// Exclusive end; may be 2^32 for the very last byte of the address space.
    quint64 end() const { return quint64(address) + quint64(data.size()); }
};

/// Address-indexed image that keeps only the bytes that actually exist.
///
/// Embedded images are usually a handful of far-apart regions (flash, option
/// bytes, calibration); a dense 32-bit buffer would cost 4 GiB for a 64 KiB
/// image. The model is therefore a sorted map of disjoint chunks. Every
/// accessor is O(log chunks); inserts merge overlapping and touching chunks.
///
/// Addresses are 32-bit (Intel HEX type 04 reaches 0xFFFFFFFF); the exclusive
/// end may be 2^32, which cannot be stored in a quint32.
class SparseImage {
public:
    SparseImage() = default;

    bool isEmpty() const { return m_byteCount == 0; }
    /// Number of distinct addresses that hold a byte.
    quint64 byteCount() const { return m_byteCount; }
    int chunkCount() const { return int(m_chunks.size()); }

    std::optional<quint32> firstAddress() const;
    /// Last address that holds a byte (not the exclusive end).
    std::optional<quint32> lastAddress() const;
    /// lastAddress - firstAddress + 1; 0 for an empty image.
    quint64 span() const;

    bool hasAddress(quint32 address) const;
    std::optional<quint8> byteAt(quint32 address) const;

    /// A copy of the disjoint ranges in ascending address order.
    QList<ImageRange> ranges() const;

    /// Write `data` at `address`, overwriting what was there. Chunks that
    /// overlap or touch the new bytes are coalesced, so reading the model back
    /// yields fewer, larger ranges.
    ///
    /// Throws ImageError when the bytes would cross 2^32, when the image would
    /// exceed kMaxImageBytes or when the chunk bound would be exceeded.
    void insert(quint32 address, const QByteArray &data);

    /// Place `other` immediately after this image's last byte. An empty image
    /// adopts `other` unchanged (its addresses are preserved).
    void append(const SparseImage &other);

    void clear();

    bool operator==(const SparseImage &other) const;
    bool operator!=(const SparseImage &other) const { return !(*this == other); }

private:
    std::map<quint32, QByteArray> m_chunks;
    quint64 m_byteCount = 0;
};

/// What to do with bytes that exist in both images and differ.
enum class MergePolicy {
    KeepRight,       ///< B overwrites A on conflicts (still reported).
    KeepLeft,        ///< A keeps its bytes; B only contributes new addresses.
    RejectOnConflict ///< Refuse the merge when any byte differs.
};

/// One run of addresses whose bytes differ between the two images.
struct ConflictRange {
    quint32 address = 0;
    /// Number of differing bytes in this run (never the overlap length).
    quint64 length = 0;
    QByteArray leftPreview;
    QByteArray rightPreview;
};

struct MergeStats {
    quint64 leftBytes = 0;
    quint64 rightBytes = 0;
    /// Addresses present in both images.
    quint64 overlapBytes = 0;
    /// Overlap addresses whose bytes are equal.
    quint64 identicalBytes = 0;
    /// Overlap addresses whose bytes differ.
    quint64 conflictBytes = 0;
    quint64 leftOnlyBytes = 0;
    quint64 rightOnlyBytes = 0;
    quint64 mergedBytes = 0;
    /// Number of conflict runs, including runs beyond the retained list.
    quint64 conflictRangeCount = 0;
    /// True when `conflicts` holds only the first kMaxRangeRows runs.
    bool conflictsTruncated = false;
};

struct MergeResult {
    SparseImage merged;
    MergeStats stats;
    QList<ConflictRange> conflicts;

    bool hasConflicts() const { return stats.conflictBytes != 0; }
};

/// Merge `right` into a copy of `left` according to `policy`.
///
/// Throws ImageError for RejectOnConflict when any overlap byte differs, and
/// when the union exceeds the image bounds.
MergeResult mergeImages(const SparseImage &left,
                        const SparseImage &right,
                        MergePolicy policy = MergePolicy::KeepRight);

enum class DiffKind {
    Added,   ///< addresses only in the right image
    Removed, ///< addresses only in the left image
    Changed, ///< addresses in both, with different bytes
};

struct DiffRange {
    DiffKind kind = DiffKind::Changed;
    quint32 address = 0;
    quint64 length = 0;
    /// Up to kPreviewBytes leading bytes; empty when the side is absent.
    QByteArray leftPreview;
    QByteArray rightPreview;
};

struct CompareStats {
    quint64 leftBytes = 0;
    quint64 rightBytes = 0;
    /// Overlap addresses with equal bytes.
    quint64 sameBytes = 0;
    quint64 addedBytes = 0;
    quint64 removedBytes = 0;
    quint64 changedBytes = 0;
    /// Number of diff runs, including runs beyond the retained list.
    quint64 rangeCount = 0;
    /// True when `ranges` holds only the first kMaxRangeRows runs.
    bool rangesTruncated = false;
};

struct ImageComparison {
    CompareStats stats;
    QList<DiffRange> ranges;
};

/// Compare `left` against `right` address by address. Contiguous runs of the
/// same kind are reported once; the lists are capped at kMaxRangeRows while the
/// counters stay exact.
ImageComparison compareImages(const SparseImage &left, const SparseImage &right);

} // namespace egt::fwmerge
