#include "tools/bus/domain/SpiDecoder.h"

#include <QPair>
#include <QVector>

#include <algorithm>
#include <cmath>

namespace egt::bus {
namespace {

QString hexWord(quint32 value, int bits)
{
    const int digits = std::max(1, (bits + 3) / 4);
    return QStringLiteral("0x")
        + QString::number(value, 16).toUpper().rightJustified(digits, QLatin1Char('0'));
}

QString modeText(const SpiConfig &config)
{
    return QStringLiteral("模式 %1（CPOL=%2，CPHA=%3）")
        .arg(config.cpol * 2 + config.cpha)
        .arg(config.cpol)
        .arg(config.cpha);
}

struct Word {
    double time = 0.0;
    bool hasMosi = false;
    bool hasMiso = false;
    quint32 mosi = 0;
    quint32 miso = 0;
    int bits = 0;
};

QString wordLabel(const SpiConfig &config, const Word &word)
{
    if (word.hasMosi && word.hasMiso) {
        return QStringLiteral("M:%1 S:%2")
            .arg(hexWord(word.mosi, config.bits), hexWord(word.miso, config.bits));
    }
    if (word.hasMosi) {
        return QStringLiteral("M:%1").arg(hexWord(word.mosi, config.bits));
    }
    return QStringLiteral("S:%1").arg(hexWord(word.miso, config.bits));
}

QString wordDetail(const SpiConfig &config, const Word &word)
{
    QString detail = QStringLiteral("%1 位，%2，%3")
                         .arg(word.bits)
                         .arg(modeText(config),
                              config.bitOrder == SpiBitOrder::MsbFirst
                                  ? QStringLiteral("MSB 优先")
                                  : QStringLiteral("LSB 优先"));
    if (word.hasMosi) {
        detail += QStringLiteral("，MOSI %1").arg(hexWord(word.mosi, config.bits));
    }
    if (word.hasMiso) {
        detail += QStringLiteral("，MISO %1").arg(hexWord(word.miso, config.bits));
    }
    return detail;
}

} // namespace

DecodeResult decodeSpi(const Capture &capture, const SpiConfig &config, DecodeLimits limits)
{
    DecodeResult result;
    const int sclkChannel = capture.channelIndex(config.sclk);
    if (sclkChannel < 0) {
        result.error = QStringLiteral("通道 %1 不在 CSV 表头中").arg(config.sclk);
        return result;
    }
    const bool hasMosi = !config.mosi.trimmed().isEmpty();
    const bool hasMiso = !config.miso.trimmed().isEmpty();
    if (!hasMosi && !hasMiso) {
        result.error = QStringLiteral("SPI 至少需要 MOSI 或 MISO 之一");
        return result;
    }
    const int mosiChannel = hasMosi ? capture.channelIndex(config.mosi) : -1;
    const int misoChannel = hasMiso ? capture.channelIndex(config.miso) : -1;
    if (hasMosi && mosiChannel < 0) {
        result.error = QStringLiteral("通道 %1 不在 CSV 表头中").arg(config.mosi);
        return result;
    }
    if (hasMiso && misoChannel < 0) {
        result.error = QStringLiteral("通道 %1 不在 CSV 表头中").arg(config.miso);
        return result;
    }
    const bool hasCs = !config.cs.trimmed().isEmpty();
    const int csChannel = hasCs ? capture.channelIndex(config.cs) : -1;
    if (hasCs && csChannel < 0) {
        result.error = QStringLiteral("通道 %1 不在 CSV 表头中").arg(config.cs);
        return result;
    }
    result.ok = true;
    if (!capture.hasRows()) {
        return result;
    }

    EventSink sink(&result.events, limits.maxEvents, &result.stats);
    const int sampleLevel = ((config.cpol == 0) == (config.cpha == 0)) ? 1 : 0;
    const int sclkCount = capture.transitionCount(sclkChannel);
    const int bits = config.bits;

    // Collect the sample-edge times once; CS intervals then binary-search them.
    QVector<double> samples;
    samples.reserve(sclkCount);
    for (int index = 0; index < sclkCount; ++index) {
        const Transition transition = capture.transitionAt(sclkChannel, index);
        if (transition.level == sampleLevel && transition.time > capture.startTime()) {
            samples.append(transition.time);
        }
    }

    QVector<QPair<double, double>> intervals; // [assert, release)
    QVector<bool> intervalClosedByCs;
    if (hasCs) {
        const quint8 activeLevel = 0;
        bool active = capture.levelAt(csChannel, capture.startTime()) == activeLevel;
        double asserted = active ? capture.startTime() : 0.0;
        const int csCount = capture.transitionCount(csChannel);
        for (int index = 0; index < csCount; ++index) {
            const Transition transition = capture.transitionAt(csChannel, index);
            const bool nowActive = transition.level == activeLevel;
            if (nowActive && !active) {
                asserted = transition.time;
                active = true;
            } else if (!nowActive && active) {
                intervals.append(qMakePair(asserted, transition.time));
                intervalClosedByCs.append(true);
                active = false;
            }
        }
        if (active) {
            intervals.append(qMakePair(asserted, capture.endTime()));
            intervalClosedByCs.append(false); // the capture ended while CS was low
        }
    } else {
        intervals.append(qMakePair(capture.startTime(), capture.endTime()));
        intervalClosedByCs.append(false);
    }

    auto decodeInterval = [&](double start, double end, bool closedByCs) {
        const int first = int(std::lower_bound(samples.begin(), samples.end(), start)
                              - samples.begin());
        const int last = int(std::upper_bound(samples.begin(), samples.end(), end)
                             - samples.begin());
        if (first >= last) {
            return;
        }

        Word word;
        word.hasMosi = hasMosi;
        word.hasMiso = hasMiso;
        int bitIndex = 0;
        int words = 0;
        for (int index = first; index < last; ++index) {
            const double time = samples.at(index);
            if (bitIndex == 0) {
                word.time = time;
                word.mosi = 0;
                word.miso = 0;
            }
            const int position = config.bitOrder == SpiBitOrder::MsbFirst
                ? bits - 1 - bitIndex
                : bitIndex;
            if (hasMosi) {
                word.mosi |= quint32(capture.levelAt(mosiChannel, time)) << position;
            }
            if (hasMiso) {
                word.miso |= quint32(capture.levelAt(misoChannel, time)) << position;
            }
            ++bitIndex;
            if (bitIndex == bits) {
                word.bits = bits;
                BusEvent event;
                event.time = word.time;
                event.protocol = BusProtocol::Spi;
                event.kind = QLatin1String(kinds::kSpiWord);
                event.summary = wordLabel(config, word);
                event.detail = wordDetail(config, word);
                sink.push(event);
                ++words;
                ++result.stats.spiWords;
                word = Word{};
                word.hasMosi = hasMosi;
                word.hasMiso = hasMiso;
                bitIndex = 0;
            }
        }

        if (bitIndex != 0) {
            BusEvent error;
            error.time = word.time;
            error.protocol = BusProtocol::Spi;
            error.kind = QLatin1String(kinds::kSpiError);
            error.summary = closedByCs
                ? QStringLiteral("CS 在词中拉高：丢弃 %1/%2 位").arg(bitIndex).arg(bits)
                : QStringLiteral("采集结束在词中：丢弃 %1/%2 位").arg(bitIndex).arg(bits);
            error.detail = QStringLiteral("%1，词宽 %2 位").arg(modeText(config)).arg(bits);
            error.error = true;
            sink.push(error);
            ++result.stats.spiErrors;
        }

        if (words > 0) {
            BusEvent transfer;
            transfer.time = samples.at(first);
            transfer.protocol = BusProtocol::Spi;
            transfer.kind = QLatin1String(kinds::kSpiTransfer);
            transfer.summary = QStringLiteral("%1 个词").arg(words);
            transfer.detail = hasCs
                ? QStringLiteral("CS 有效区间 %1..%2 s，%3，词宽 %4 位")
                      .arg(start, 0, 'f', 9)
                      .arg(end, 0, 'f', 9)
                      .arg(modeText(config))
                      .arg(bits)
                : QStringLiteral("无 CS，按 %1 位分词，%2，%3 个采样沿")
                      .arg(bits)
                      .arg(modeText(config))
                      .arg(last - first);
            sink.push(transfer);
            ++result.stats.spiTransfers;
        }
    };

    for (int index = 0; index < int(intervals.size()); ++index) {
        decodeInterval(intervals.at(index).first, intervals.at(index).second,
                       intervalClosedByCs.at(index));
    }

    result.truncated = sink.truncated();
    return result;
}

} // namespace egt::bus
