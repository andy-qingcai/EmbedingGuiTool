#pragma once

#include "tools/fwmerge/domain/image.h"

#include <QByteArray>

namespace egt::fwmerge {

struct HexParseOptions {
    /// Record bound for one file; tests lower it instead of generating a
    /// million records.
    int maxRecords = kMaxIntelHexRecords;
    /// Image bound checked by the parser (never above kMaxImageBytes because
    /// SparseImage enforces that itself).
    quint64 maxImageBytes = kMaxImageBytes;
};

struct HexParseResult {
    SparseImage image;
    int records = 0;
    int dataRecords = 0;
};

/// Parse an Intel HEX text.
///
/// Supported record types are 00 (data), 01 (EOF), 02 (extended segment
/// address) and 04 (extended linear address). Anything else is rejected.
/// Every record's checksum must make the byte sum zero. Blank lines are
/// ignored; a missing EOF record and content after EOF are errors. Overlapping
/// data records inside one file are legal and the later record wins.
///
/// Throws HexError with the 1-based line number for malformed input.
HexParseResult parseIntelHex(const QByteArray &text, const HexParseOptions &options = {});

/// Serialise the image as Intel HEX (type 04 records when the upper 16 address
/// bits change, 16-byte data records, final EOF). Lines end with CRLF.
QByteArray toIntelHex(const SparseImage &image);

} // namespace egt::fwmerge
