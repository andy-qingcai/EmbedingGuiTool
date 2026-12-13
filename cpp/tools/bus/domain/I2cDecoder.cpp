#include "tools/bus/domain/I2cDecoder.h"

#include <algorithm>
#include <cmath>

namespace egt::bus {
namespace {

QString hexByte(quint8 value)
{
    return QStringLiteral("0x") + QString::number(value, 16).toUpper().rightJustified(
                                     2, QLatin1Char('0'));
}

QString hexBytes(const QVector<quint8> &bytes)
{
    QStringList parts;
    parts.reserve(bytes.size());
    for (quint8 byte : bytes) {
        parts.append(QString::number(byte, 16).toUpper().rightJustified(2, QLatin1Char('0')));
    }
    return parts.join(QLatin1Char(' '));
}

QString ackText(bool ack)
{
    return ack ? QStringLiteral("ACK") : QStringLiteral("NACK");
}

struct Segment {
    double start = 0.0;
    int address = -1;
    bool read = false;
    bool addressAcked = false;
    int addressAckSeen = 0;
    QVector<quint8> bytes;
    QVector<bool> acks;
    int nacks = 0;
    bool truncated = false;
};

QString segmentLabel(const Segment &segment)
{
    const QString direction = segment.read ? QStringLiteral("R") : QStringLiteral("W");
    const QString address = segment.address < 0
        ? QStringLiteral("?")
        : QStringLiteral("0x")
              + QString::number(segment.address, 16).toUpper().rightJustified(
                  2, QLatin1Char('0'));
    QString acks;
    for (bool ack : segment.acks) {
        acks.append(ack ? QLatin1Char('A') : QLatin1Char('N'));
    }
    if (segment.addressAckSeen > 0) {
        acks.prepend(segment.addressAcked ? QLatin1Char('A') : QLatin1Char('N'));
    }
    if (acks.isEmpty()) {
        acks = QStringLiteral("-");
    }
    return QStringLiteral("%1 %2 [%3] %4")
        .arg(direction, address, hexBytes(segment.bytes), acks);
}

} // namespace

DecodeResult decodeI2c(const Capture &capture, const I2cConfig &config, DecodeLimits limits)
{
    DecodeResult result;
    const int sclChannel = capture.channelIndex(config.scl);
    const int sdaChannel = capture.channelIndex(config.sda);
    if (sclChannel < 0) {
        result.error = QStringLiteral("通道 %1 不在 CSV 表头中").arg(config.scl);
        return result;
    }
    if (sdaChannel < 0) {
        result.error = QStringLiteral("通道 %1 不在 CSV 表头中").arg(config.sda);
        return result;
    }
    result.ok = true;
    if (!capture.hasRows()) {
        return result;
    }

    EventSink sink(&result.events, limits.maxEvents, &result.stats);
    const int sdaCount = capture.transitionCount(sdaChannel);
    const int sclCount = capture.transitionCount(sclChannel);

    bool inTransfer = false;
    bool addressPhase = false;
    int bitCount = 0;
    quint32 shift = 0;
    double byteStart = 0.0;
    int dataIndex = 0;
    Segment segment;

    auto emitTransfer = [&](double time, bool endOfCapture) {
        if (!inTransfer) {
            return;
        }
        BusEvent event;
        event.time = time;
        event.protocol = BusProtocol::I2c;
        event.kind = QLatin1String(kinds::kI2cTransfer);
        event.summary = segmentLabel(segment);
        event.detail = QStringLiteral("地址 %1，%2，%3 个数据字节，ACK %4，NACK %5")
                           .arg(segment.address < 0
                                    ? QStringLiteral("无")
                                    : QStringLiteral("0x")
                                          + QString::number(segment.address, 16)
                                                .toUpper()
                                                .rightJustified(2, QLatin1Char('0')))
                           .arg(segment.read ? QStringLiteral("读") : QStringLiteral("写"))
                           .arg(segment.bytes.size())
                           .arg(int(std::count(segment.acks.begin(), segment.acks.end(), true)))
                           .arg(segment.nacks);
        const bool noAddress = segment.address < 0;
        const bool partial = endOfCapture && (bitCount != 0 || inTransfer);
        if (partial) {
            segment.truncated = true;
            event.detail += QStringLiteral("；采集结束前没有 STOP");
        }
        if (noAddress) {
            event.detail += QStringLiteral("；没有完整地址");
        }
        event.error = noAddress || partial;
        sink.push(event);
        ++result.stats.i2cTransactions;
    };

    auto resetSegment = [&](double start) {
        segment = Segment{};
        segment.start = start;
        inTransfer = true;
        addressPhase = true;
        bitCount = 0;
        shift = 0;
        dataIndex = 0;
    };

    int sdaIndex = 0;
    int sclIndex = 0;
    // The first row of a channel establishes its initial level; it is not a
    // bus change even when that level happens to be "high"/"low".
    while (sdaIndex < sdaCount
           && capture.transitionAt(sdaChannel, sdaIndex).time <= capture.startTime()) {
        ++sdaIndex;
    }
    while (sclIndex < sclCount
           && capture.transitionAt(sclChannel, sclIndex).time <= capture.startTime()) {
        ++sclIndex;
    }
    while (sdaIndex < sdaCount || sclIndex < sclCount) {
        const Transition sda = sdaIndex < sdaCount ? capture.transitionAt(sdaChannel, sdaIndex)
                                                   : Transition{};
        const bool hasSda = sdaIndex < sdaCount;
        double sclTime = 0.0;
        bool hasScl = false;
        for (int scan = sclIndex; scan < sclCount; ++scan) {
            const Transition transition = capture.transitionAt(sclChannel, scan);
            if (transition.level == 1) {
                sclTime = transition.time;
                hasScl = true;
                break;
            }
        }
        // SDA changes are handled first on a tie: they decide whether a
        // simultaneous clock movement is a START/STOP or an ordinary bit.
        const bool takeSda = hasSda && (!hasScl || sda.time <= sclTime);
        const double time = takeSda ? sda.time : sclTime;

        if (takeSda) {
            ++sdaIndex;
            const quint8 before = capture.levelBefore(sclChannel, time);
            if (before == 1) {
                if (sda.level == 0) { // START / repeated START
                    if (inTransfer) {
                        BusEvent repeat;
                        repeat.time = time;
                        repeat.protocol = BusProtocol::I2c;
                        repeat.kind = QLatin1String(kinds::kI2cRepeatStart);
                        repeat.summary = QStringLiteral("Sr");
                        repeat.detail = QStringLiteral("开放传输中的重复 START");
                        sink.push(repeat);
                        ++result.stats.i2cRepeatedStarts;
                        emitTransfer(time, false);
                    } else {
                        BusEvent start;
                        start.time = time;
                        start.protocol = BusProtocol::I2c;
                        start.kind = QLatin1String(kinds::kI2cStart);
                        start.summary = QStringLiteral("S");
                        start.detail = QStringLiteral("SCL 高电平期间 SDA 下降");
                        sink.push(start);
                    }
                    resetSegment(time);
                } else { // STOP
                    if (inTransfer) {
                        emitTransfer(time, false);
                        BusEvent stop;
                        stop.time = time;
                        stop.protocol = BusProtocol::I2c;
                        stop.kind = QLatin1String(kinds::kI2cStop);
                        stop.summary = QStringLiteral("P");
                        stop.detail = QStringLiteral("SCL 高电平期间 SDA 上升");
                        sink.push(stop);
                        inTransfer = false;
                        addressPhase = false;
                    } else {
                        BusEvent spurious;
                        spurious.time = time;
                        spurious.protocol = BusProtocol::I2c;
                        spurious.kind = QLatin1String(kinds::kI2cError);
                        spurious.summary = QStringLiteral("孤立的 STOP");
                        spurious.detail = QStringLiteral("没有 START 的 STOP");
                        spurious.error = true;
                        sink.push(spurious);
                    }
                }
            }
            continue;
        }

        // Advance to this rising edge and consume the SCL transitions before it
        // (falling edges and the sampled one).
        while (sclIndex < sclCount) {
            const Transition transition = capture.transitionAt(sclChannel, sclIndex);
            ++sclIndex;
            if (transition.level == 1 && transition.time == sclTime) {
                break;
            }
        }
        if (!inTransfer) {
            continue;
        }

        const quint8 sdaLevel = capture.levelAt(sdaChannel, time);
        if (bitCount < 8) {
            if (bitCount == 0) {
                byteStart = time;
            }
            shift = (shift << 1) | quint32(sdaLevel);
            ++bitCount;
        } else {
            const bool ack = sdaLevel == 0;
            const quint8 byte = quint8(shift & 0xFF);
            if (addressPhase) {
                segment.address = int(byte >> 1);
                segment.read = (byte & 1) != 0;
                segment.addressAcked = ack;
                segment.addressAckSeen = 1;
                if (!ack) {
                    ++segment.nacks;
                    ++result.stats.i2cNacks;
                }
                BusEvent event;
                event.time = byteStart;
                event.protocol = BusProtocol::I2c;
                event.kind = QLatin1String(kinds::kI2cAddress);
                event.summary = QStringLiteral("%1 %2 (%3)")
                                    .arg(hexByte(byte >> 1),
                                         segment.read ? QStringLiteral("R") : QStringLiteral("W"),
                                         ackText(ack));
                event.detail = QStringLiteral("7 位地址 %1，读写位 %2，原始字节 %3，应答 %4")
                                   .arg(hexByte(byte >> 1),
                                        segment.read ? QStringLiteral("R（1）")
                                                     : QStringLiteral("W（0）"),
                                        hexByte(byte), ackText(ack));
                sink.push(event);
                ++result.stats.i2cAddresses;
                addressPhase = false;
            } else {
                segment.bytes.append(byte);
                segment.acks.append(ack);
                if (!ack) {
                    ++segment.nacks;
                    ++result.stats.i2cNacks;
                }
                BusEvent event;
                event.time = byteStart;
                event.protocol = BusProtocol::I2c;
                event.kind = QLatin1String(kinds::kI2cData);
                event.summary = QStringLiteral("%1 (%2)").arg(hexByte(byte), ackText(ack));
                event.detail = QStringLiteral("第 %1 个数据字节，应答 %2")
                                   .arg(dataIndex + 1)
                                   .arg(ackText(ack));
                sink.push(event);
                ++dataIndex;
                ++result.stats.i2cDataBytes;
            }
            bitCount = 0;
            shift = 0;
        }
    }

    if (inTransfer) {
        emitTransfer(capture.endTime(), true);
        inTransfer = false;
    }
    result.truncated = sink.truncated();
    return result;
}

} // namespace egt::bus
