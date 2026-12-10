#include "tools/crc/domain/Crc.h"

namespace egt::crc {
namespace {
quint64 reflect(quint64 value, int width)
{
    quint64 result = 0;
    for (int i = 0; i < width; ++i) {
        result = (result << 1) | (value & 1);
        value >>= 1;
    }
    return result;
}
} // namespace

const QVector<CrcModel> &catalog()
{
    static const QVector<CrcModel> models = {
        {QStringLiteral("CRC-8"), 8, 0x07, 0x00, false, false, 0x00},
        {QStringLiteral("CRC-8/MAXIM"), 8, 0x31, 0x00, true, true, 0x00},
        {QStringLiteral("CRC-16/MODBUS"), 16, 0x8005, 0xFFFF, true, true, 0x0000},
        {QStringLiteral("CRC-16/CCITT-FALSE"), 16, 0x1021, 0xFFFF, false, false, 0x0000},
        {QStringLiteral("CRC-16/XMODEM"), 16, 0x1021, 0x0000, false, false, 0x0000},
        {QStringLiteral("CRC-16/X25"), 16, 0x1021, 0xFFFF, true, true, 0xFFFF},
        {QStringLiteral("CRC-32"), 32, 0x04C11DB7, 0xFFFFFFFF, true, true, 0xFFFFFFFF},
    };
    return models;
}

bool findModel(const QString &name, CrcModel *model)
{
    for (const CrcModel &candidate : catalog()) {
        if (candidate.name == name) {
            if (model != nullptr) {
                *model = candidate;
            }
            return true;
        }
    }
    return false;
}

quint64 compute(const CrcModel &model, const QByteArray &data)
{
    const quint64 mask = model.width == 64 ? ~quint64(0)
                                           : ((quint64(1) << model.width) - 1);
    quint64 value = 0;
    if (model.refin) {
        value = reflect(model.init, model.width);
        const quint64 poly = reflect(model.poly, model.width);
        for (char byte : data) {
            value ^= static_cast<quint8>(byte);
            for (int i = 0; i < 8; ++i) {
                value = (value & 1) ? ((value >> 1) ^ poly) : (value >> 1);
            }
        }
        if (!model.refout) {
            value = reflect(value, model.width);
        }
    } else {
        value = model.init;
        const quint64 top = quint64(1) << (model.width - 1);
        for (char byte : data) {
            value ^= static_cast<quint64>(static_cast<quint8>(byte)) << (model.width - 8);
            for (int i = 0; i < 8; ++i) {
                value = (value & top) ? ((value << 1) ^ model.poly) : (value << 1);
            }
            value &= mask;
        }
        if (model.refout) {
            value = reflect(value, model.width);
        }
    }
    return (value ^ model.xorout) & mask;
}

QString formatResult(quint64 value, int width)
{
    if (width < 1) {
        return {};
    }
    const int digits = (width + 7) / 8 * 2;
    return QStringLiteral("%1").arg(value, digits, 16, QLatin1Char('0')).toUpper();
}

} // namespace egt::crc
