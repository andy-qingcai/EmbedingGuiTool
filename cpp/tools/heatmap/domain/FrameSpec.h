#pragma once

#include <QByteArray>
#include <QString>

namespace egt::heatmap {

enum class CellFormat { U8, S8, U16, S16, U32, S32, F32 };

/// Fixed binary matrix frame layout. `header` synchronises frames, `cellOffset`
/// skips bytes after the header (sequence number, length, ...) and
/// `frameLength` may be larger than the payload to skip a trailing checksum.
struct FrameSpec {
    QByteArray header;
    int rows = 24;
    int cols = 32;
    CellFormat format = CellFormat::U8;
    bool littleEndian = true;
    int cellOffset = 1;
    int frameLength = 772;

    int cellBytes() const;
    int payloadBytes() const;
    int requiredBytes() const;
    bool validate(QString *error) const;
};

QString cellFormatName(CellFormat format);

} // namespace egt::heatmap
