#pragma once

#include "tools/fwmerge/domain/binary.h"
#include "tools/fwmerge/domain/image.h"

#include <QString>

#include <optional>

namespace egt::fwmerge {

/// How a file is interpreted. Auto sniffs the content (a leading ':' means
/// Intel HEX, anything else is raw BIN); explicit formats never guess.
enum class ImageFormat {
    Auto,
    IntelHex,
    Binary,
};

inline QString imageFormatName(ImageFormat format)
{
    switch (format) {
    case ImageFormat::Auto:
        return QStringLiteral("自动");
    case ImageFormat::IntelHex:
        return QStringLiteral("HEX");
    case ImageFormat::Binary:
        return QStringLiteral("BIN");
    }
    return QStringLiteral("未知");
}

struct ImageLoadRequest {
    QString path;
    ImageFormat format = ImageFormat::Auto;
    /// Only used for BIN (explicit or detected).
    quint32 baseAddress = 0;
};

struct ImageInfo {
    QString path;
    /// The resolved format; never Auto after a successful load.
    ImageFormat format = ImageFormat::IntelHex;
    quint64 byteCount = 0;
    int chunkCount = 0;
    std::optional<quint32> firstAddress;
    std::optional<quint32> lastAddress;
    /// Intel HEX records read (including EOF); 0 for BIN.
    int recordCount = 0;
};

struct LoadedImage {
    ImageInfo info;
    SparseImage image;
};

struct ExportRequest {
    QString path;
    ImageFormat format = ImageFormat::IntelHex;
    /// Base address and gap policy for BIN exports.
    BinWriteOptions binary;
};

struct ExportResult {
    QString path;
    ImageFormat format = ImageFormat::IntelHex;
    qint64 bytesWritten = 0;
};

} // namespace egt::fwmerge
