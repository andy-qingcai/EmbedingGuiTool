#include "tools/bus/domain/UartDecoder.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace egt::bus {
namespace {

QString hexValue(quint32 value, int dataBits)
{
    const int digits = std::max(2, (dataBits + 3) / 4);
    const QString text = QString::number(value, 16).toUpper().rightJustified(
        digits, QLatin1Char('0'));
    return QStringLiteral("0x") + text;
}

QString printable(quint32 value, int dataBits)
{
    const quint32 mask = dataBits >= 32 ? 0xFFFFFFFFu : ((1u << dataBits) - 1u);
    const quint32 truncated = value & mask;
    if (truncated >= 0x20 && truncated <= 0x7E) {
        return QStringLiteral(" '%1'").arg(QChar(ushort(truncated)));
    }
    return {};
}

int popcount(quint32 value)
{
    int count = 0;
    while (value != 0) {
        value &= value - 1;
        ++count;
    }
    return count;
}

QString frameDetail(const UartConfig &config, double start)
{
    return QStringLiteral("通道 %1，%2 bps，%3%4%5，起始 %6 s")
        .arg(config.channel)
        .arg(config.baud)
        .arg(config.dataBits)
        .arg(parityCode(config.parity))
        .arg(config.stopBits)
        .arg(start, 0, 'f', 9);
}

} // namespace

DecodeResult decodeUart(const Capture &capture, const UartConfig &config, DecodeLimits limits)
{
    DecodeResult result;
    const int channel = capture.channelIndex(config.channel);
    if (channel < 0) {
        result.error = QStringLiteral("通道 %1 不在 CSV 表头中").arg(config.channel);
        return result;
    }
    result.ok = true;
    if (!capture.hasRows()) {
        return result;
    }

    EventSink sink(&result.events, limits.maxEvents, &result.stats);
    const double bitPeriod = 1.0 / double(config.baud);
    const int parityBits = config.parity == UartParity::None ? 0 : 1;
    const int frameBits = 1 + config.dataBits + parityBits + config.stopBits;
    const double end = capture.endTime();
    const int transitionCount = capture.transitionCount(channel);
    const double startTime = capture.startTime();

    double nextAllowed = -std::numeric_limits<double>::infinity();
    for (int index = 0; index < transitionCount; ++index) {
        const Transition transition = capture.transitionAt(channel, index);
        if (transition.level != 0) {
            continue; // start bits are falling edges
        }
        if (transition.time <= startTime) {
            continue; // the first row establishes the initial level, not an edge
        }
        const double start = transition.time;
        if (start < nextAllowed - bitPeriod * 0.02) {
            continue; // inside the frame already decoded
        }

        const double startSample = start + bitPeriod * 0.5;
        const double lastSample =
            start + (1.5 + config.dataBits + parityBits + config.stopBits - 1) * bitPeriod;
        if (startSample > end + bitPeriod * 1e-6 || lastSample > end + bitPeriod * 1e-6) {
            BusEvent event;
            event.time = start;
            event.protocol = BusProtocol::Uart;
            event.kind = QLatin1String(kinds::kUartError);
            event.summary = QStringLiteral("帧在采集结束前被截断");
            event.detail = frameDetail(config, start);
            event.error = true;
            sink.push(event);
            break;
        }
        if (capture.levelAt(channel, startSample) != 0) {
            BusEvent event;
            event.time = start;
            event.protocol = BusProtocol::Uart;
            event.kind = QLatin1String(kinds::kUartError);
            event.summary = QStringLiteral("伪起始位（起始位中点不是低电平）");
            event.detail = frameDetail(config, start);
            event.error = true;
            sink.push(event);
            continue;
        }

        quint32 value = 0;
        for (int bit = 0; bit < config.dataBits; ++bit) {
            const double sample = start + (1.5 + bit) * bitPeriod;
            const quint8 level = capture.levelAt(channel, sample);
            value |= quint32(level) << bit; // LSB first
        }

        bool parityError = false;
        if (parityBits != 0) {
            const double sample =
                start + (1.5 + config.dataBits) * bitPeriod;
            const quint8 parityLevel = capture.levelAt(channel, sample);
            const int ones = popcount(value) + int(parityLevel);
            if (config.parity == UartParity::Even && (ones % 2) != 0) {
                parityError = true;
            } else if (config.parity == UartParity::Odd && (ones % 2) != 1) {
                parityError = true;
            }
        }

        bool framingError = false;
        for (int stop = 0; stop < config.stopBits; ++stop) {
            const double sample =
                start + (1.5 + config.dataBits + parityBits + stop) * bitPeriod;
            if (sample > end + bitPeriod * 1e-6) {
                break;
            }
            if (capture.levelAt(channel, sample) != 1) {
                framingError = true;
            }
        }

        const quint32 mask =
            config.dataBits >= 32 ? 0xFFFFFFFFu : ((1u << config.dataBits) - 1u);
        value &= mask;

        BusEvent event;
        event.time = start;
        event.protocol = BusProtocol::Uart;
        event.kind = QLatin1String(kinds::kUartByte);
        event.summary = hexValue(value, config.dataBits) + printable(value, config.dataBits);
        event.detail = frameDetail(config, start);
        if (parityError) {
            event.detail += QStringLiteral("；校验错误");
        }
        if (framingError) {
            event.detail += QStringLiteral("；停止位错误");
        }
        event.error = parityError || framingError;
        sink.push(event);

        ++result.stats.uartBytes;
        if (parityError) {
            ++result.stats.uartParityErrors;
        }
        if (framingError) {
            ++result.stats.uartFramingErrors;
        }

        nextAllowed = start + (frameBits - 0.25) * bitPeriod;
    }

    result.truncated = sink.truncated();
    return result;
}

} // namespace egt::bus
