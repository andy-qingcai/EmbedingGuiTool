#include "tools/ppk2/domain/protocol.h"

#include <cmath>

namespace egt::ppk2::domain {

namespace {

QByteArray single(Cmd cmd)
{
    return QByteArray(1, static_cast<char>(cmd));
}

} // namespace

QByteArray cmdGetMetadata()
{
    return single(Cmd::GetMetadata);
}

QByteArray cmdStart()
{
    return single(Cmd::AverageStart);
}

QByteArray cmdStop()
{
    return single(Cmd::AverageStop);
}

QByteArray cmdSetMode(MeasurementMode mode)
{
    QByteArray frame = single(Cmd::SetPowerMode);
    frame.append(static_cast<char>(mode));
    return frame;
}

QByteArray cmdSetSourceVoltage(const SourceVoltage &voltage)
{
    const auto [b1, b2] = voltage.encoded();
    QByteArray frame = single(Cmd::RegulatorSet);
    frame.append(static_cast<char>(b1));
    frame.append(static_cast<char>(b2));
    return frame;
}

QByteArray cmdSetDutPower(bool on)
{
    QByteArray frame = single(Cmd::DeviceRunningSet);
    frame.append(static_cast<char>(on ? 1 : 0));
    return frame;
}

QByteArray cmdSetResistorRange(int range)
{
    if (range < 0 || range > 4) {
        throw std::invalid_argument("resistor range must be 0-4");
    }
    QByteArray frame = single(Cmd::ResUserSet);
    frame.append(static_cast<char>(range));
    return frame;
}

QByteArray cmdSpikeFiltering(bool on)
{
    return single(on ? Cmd::SpikeFilteringOn : Cmd::SpikeFilteringOff);
}

MetadataParseResult parseMetadata(const QString &text)
{
    QHash<QString, QString> values;
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (const QString &rawLine : lines) {
        const QString line = rawLine.trimmed();
        if (line.isEmpty() || !line.contains(QLatin1Char(':'))
            || line.toUpper().startsWith(QLatin1String("END"))) {
            continue;
        }
        const int colon = line.indexOf(QLatin1Char(':'));
        const QString key = line.left(colon).trimmed().toLower();
        values.insert(key, line.mid(colon + 1).trimmed());
    }

    auto num = [&values](const QString &key, double fallback) {
        if (!values.contains(key)) {
            return fallback;
        }
        bool ok = false;
        const double value = values.value(key).toDouble(&ok);
        return ok ? value : fallback;
    };

    CalibrationTable calibration;
    static const QStringList fields = {QStringLiteral("r"),  QStringLiteral("gs"),
                                       QStringLiteral("gi"), QStringLiteral("o"),
                                       QStringLiteral("s"),  QStringLiteral("i"),
                                       QStringLiteral("ug")};
    for (const QString &field : fields) {
        for (int index = 0; index < kRangeCount; ++index) {
            const QString key = field + QString::number(index);
            if (!values.contains(key)) {
                continue;
            }
            bool ok = false;
            const double value = values.value(key).toDouble(&ok);
            if (!ok) {
                continue;
            }
            try {
                calibration = calibration.overridden(field, index, value);
            } catch (const std::invalid_argument &) {
                // same tolerance as the Python parser: a bad field never aborts the parse
            }
        }
    }

    DeviceIdentity identity;
    const int hw = static_cast<int>(num(QStringLiteral("hw"), 0.0));
    if (hw != 0) {
        identity.hwCode = hw;
    }
    identity.ia = num(QStringLiteral("ia"), std::numeric_limits<double>::quiet_NaN());
    identity.calibrated = static_cast<int>(num(QStringLiteral("calibrated"), 0.0)) != 0;
    identity.vddMv = static_cast<int>(num(QStringLiteral("vdd"), 5000.0));
    const int firmwareMode = static_cast<int>(num(QStringLiteral("mode"), 0.0));
    if (firmwareMode != 0) {
        identity.firmwareMode = firmwareMode;
    }
    identity.raw = text;
    return MetadataParseResult{identity, calibration};
}

QVector<SampleWord> SampleStreamParser::feed(const QByteArray &data)
{
    m_remainder.append(data);
    const int usable = m_remainder.size() - m_remainder.size() % 4;
    QVector<SampleWord> words;
    words.reserve(usable / 4);
    for (int offset = 0; offset < usable; offset += 4) {
        const auto *bytes = reinterpret_cast<const uchar *>(m_remainder.constData() + offset);
        const quint32 word = static_cast<quint32>(bytes[0])
            | (static_cast<quint32>(bytes[1]) << 8)
            | (static_cast<quint32>(bytes[2]) << 16)
            | (static_cast<quint32>(bytes[3]) << 24);
        words.append(SampleWord::fromUint32(word));
    }
    m_remainder = m_remainder.mid(usable);
    return words;
}

} // namespace egt::ppk2::domain
