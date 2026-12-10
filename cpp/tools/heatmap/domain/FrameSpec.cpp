#include "tools/heatmap/domain/FrameSpec.h"

namespace egt::heatmap {

int FrameSpec::cellBytes() const
{
    switch (format) {
    case CellFormat::U8:
    case CellFormat::S8:
        return 1;
    case CellFormat::U16:
    case CellFormat::S16:
        return 2;
    case CellFormat::U32:
    case CellFormat::S32:
    case CellFormat::F32:
        return 4;
    }
    return 1;
}

int FrameSpec::payloadBytes() const
{
    return rows * cols * cellBytes();
}

int FrameSpec::requiredBytes() const
{
    return header.size() + cellOffset + payloadBytes();
}

bool FrameSpec::validate(QString *error) const
{
    auto fail = [error](const QString &message) {
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    if (header.size() > 16) {
        return fail(QStringLiteral("帧头最多 16 字节"));
    }
    if (rows < 1 || rows > 256 || cols < 1 || cols > 256) {
        return fail(QStringLiteral("行列必须在 1..256"));
    }
    if (rows * cols > 16384) {
        return fail(QStringLiteral("单元格总数不能超过 16384"));
    }
    if (cellOffset < 0) {
        return fail(QStringLiteral("单元格偏移不能为负"));
    }
    const int required = requiredBytes();
    if (required > 64 * 1024) {
        return fail(QStringLiteral("单帧超过 64 KiB"));
    }
    if (frameLength != 0 && frameLength < required) {
        return fail(QStringLiteral("帧长 %1 小于所需 %2 字节").arg(frameLength).arg(required));
    }
    if (header.isEmpty() && frameLength == 0) {
        return fail(QStringLiteral("没有帧头时必须指定帧长"));
    }
    return true;
}

QString cellFormatName(CellFormat format)
{
    switch (format) {
    case CellFormat::U8:
        return QStringLiteral("uint8");
    case CellFormat::S8:
        return QStringLiteral("int8");
    case CellFormat::U16:
        return QStringLiteral("uint16");
    case CellFormat::S16:
        return QStringLiteral("int16");
    case CellFormat::U32:
        return QStringLiteral("uint32");
    case CellFormat::S32:
        return QStringLiteral("int32");
    case CellFormat::F32:
        return QStringLiteral("float32");
    }
    return QStringLiteral("?");
}

} // namespace egt::heatmap
