#pragma once

#include "tools/fwmerge/domain/image.h"

#include <QByteArray>

namespace egt::fwmerge {

/// What goes into the holes when a sparse image becomes one flat BIN file.
enum class BinGapPolicy {
    FillZero,  ///< 0x00 in every hole, including before the first byte.
    FillErase, ///< 0xFF (erased flash) in every hole.
    Reject,    ///< Refuse when the image is not one dense range at baseAddress.
};

struct BinWriteOptions {
    /// Address the first byte of the BIN file represents.
    quint32 baseAddress = 0;
    BinGapPolicy gapPolicy = BinGapPolicy::FillZero;
};

/// Wrap a raw BIN in a sparse image starting at `baseAddress`.
///
/// Throws BinaryError for an empty file, a file above kMaxImageBytes, or a
/// base/size pair that would cross the 32-bit address space.
SparseImage loadBinary(const QByteArray &bytes, quint32 baseAddress);

/// Flatten an image into BIN bytes.
///
/// The output starts at `baseAddress` and ends at the image's last byte, so it
/// never grows a trailing hole. A base above the image's first byte is refused;
/// a base below it (a leading hole) and internal holes are filled according to
/// `gapPolicy`.
///
/// Throws BinaryError for an empty image, a base above the first address, a
/// size above kMaxImageBytes, or a hole under Reject.
QByteArray toBinary(const SparseImage &image, const BinWriteOptions &options);

} // namespace egt::fwmerge
