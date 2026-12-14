#include "tools/bus/domain/Import.h"

namespace egt::bus {

QString captureFormatTitle(CaptureFormat format)
{
    switch (format) {
    case CaptureFormat::Auto:
        return QStringLiteral("自动识别");
    case CaptureFormat::Csv:
        return QStringLiteral("CSV");
    case CaptureFormat::Vcd:
        return QStringLiteral("VCD");
    }
    return QStringLiteral("自动识别");
}

CaptureFormat detectCaptureFormat(const QByteArray &data)
{
    const QByteArray body = data.startsWith("\xEF\xBB\xBF") ? data.mid(3) : data;
    qsizetype offset = 0;
    while (offset <= body.size()) {
        qsizetype end = body.indexOf('\n', offset);
        if (end < 0) {
            end = body.size();
        }
        QByteArray rawLine = body.mid(offset, end - offset);
        offset = end + 1;
        if (rawLine.endsWith('\r')) {
            rawLine.chop(1);
        }
        const QString trimmed = QString::fromUtf8(rawLine).trimmed();
        if (trimmed.isEmpty()) {
            continue;
        }
        if (trimmed.startsWith(QLatin1Char('$'))
            || trimmed.contains(QStringLiteral("$timescale"), Qt::CaseInsensitive)) {
            return CaptureFormat::Vcd;
        }
        return CaptureFormat::Csv;
    }
    return CaptureFormat::Csv;
}

CaptureParseResult parseCapture(const QByteArray &data, CaptureFormat format,
                                const CaptureImportLimits &limits)
{
    const CaptureFormat effective =
        format == CaptureFormat::Auto ? detectCaptureFormat(data) : format;
    if (effective == CaptureFormat::Vcd) {
        return parseCaptureVcd(data, limits);
    }
    return parseCaptureCsv(data, limits);
}

} // namespace egt::bus
