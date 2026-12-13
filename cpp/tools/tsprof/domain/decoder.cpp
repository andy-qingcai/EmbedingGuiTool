#include "tools/tsprof/domain/decoder.h"

#include "tools/tsprof/domain/protocol.h"

#include <algorithm>
#include <cstring>
#include <optional>

namespace egt::tsprof {
namespace {

struct RawFrame {
    RecordType type = RecordType::Instant;
    quint8 channel = 0;
    quint32 payload = 0;
};

RawFrame readFrame(const QByteArray &data, qsizetype pos)
{
    const quint8 head = quint8(data.at(pos));
    RawFrame frame;
    frame.type = RecordType(head >> 5);
    frame.channel = quint8(head & 0x1Fu);
    frame.payload = readU32Le(data, pos + 1);
    return frame;
}

bool isPlausible(const RawFrame &frame, std::optional<quint32> previousTick)
{
    if (quint8(frame.type) > quint8(RecordType::Seq)) {
        return false; // types 6..7 are reserved: corruption, not a valid frame
    }
    if (!isTickType(frame.type) || !previousTick.has_value()) {
        return true;
    }
    return quint32(frame.payload - *previousTick) < kMaxPlausibleDelta;
}

/// Consecutive plausible frames starting at `pos`, used to score candidate
/// resynchronization points. A DROPCNT must directly follow a DROP because the
/// MCU writes them as a pair; that structural rule participates in the score.
/// Scanning stops at `stopAfter` frames, so a score never turns into an
/// unbounded scan of a damaged 64 MiB file.
int runLength(const QByteArray &data, qsizetype pos, int stopAfter)
{
    const qsizetype total = data.size();
    const int target = std::max(stopAfter, 1);
    std::optional<quint32> previousTick;
    std::optional<RecordType> previousType;
    int run = 0;
    qsizetype p = pos;
    while (run < target && p + kFrameBytes <= total) {
        const RawFrame frame = readFrame(data, p);
        if (frame.type == RecordType::DropCount && previousType != RecordType::Drop) {
            break;
        }
        if (!isPlausible(frame, previousTick)) {
            break;
        }
        if (isTickType(frame.type)) {
            previousTick = frame.payload;
        }
        previousType = frame.type;
        ++run;
        p += kFrameBytes;
    }
    return run;
}

void addAnomaly(Trace &trace, int maxAnomalies, const Anomaly &anomaly)
{
    if (int(trace.anomalies.size()) >= maxAnomalies) {
        trace.suppressedAnomalies += 1;
        return;
    }
    trace.anomalies.append(anomaly);
}

/// Decoder state at the last SEQ frame. A damaged stretch makes every record
/// after that anchor untrusted (a spliced frame may still look plausible), so
/// the decoder rolls back here before resynchronizing.
struct Anchor {
    qsizetype eventCount = 0;
    qsizetype gapCount = 0;
    qsizetype seqCount = 0;
    quint64 t = 0;
    quint32 previousTick = 0;
    quint64 lastTick = 0;
    quint64 droppedTotal = 0;
    quint64 dropRecords = 0;
    quint64 seqLost = 0;
    quint64 rolledLost = 0;
};

} // namespace

DecodeResult decodeTrace(const QByteArray &data, const DecodeLimits &limits)
{
    DecodeResult result;
    Trace &trace = result.trace;

    const qsizetype total = data.size();
    if (qint64(total) > limits.maxBytes) {
        result.error = QStringLiteral("输入过大：%1 字节，上限 %2 字节")
                           .arg(total)
                           .arg(limits.maxBytes);
        return result;
    }
    if (total < kHeaderMinBytes) {
        result.error = QStringLiteral("数据不足 %1 字节，无法读取 TSTRP v2 会话头")
                           .arg(kHeaderMinBytes);
        return result;
    }
    if (std::memcmp(data.constData(), "TSTR", 4) != 0) {
        result.error = QStringLiteral("magic 不是 \"TSTR\"（不是 TSTRP v2 会话）");
        return result;
    }
    const quint8 version = quint8(data.at(4));
    if (version != kVersion) {
        result.error = QStringLiteral("不支持的协议版本 %1（本工具需要 v2）").arg(version);
        return result;
    }
    trace.tickHz = readU32Le(data, 5);
    if (trace.tickHz == 0) {
        result.error = QStringLiteral("tick_hz 为 0，时间轴无法换算");
        return result;
    }
    trace.flags = quint8(data.at(9));
    const int channelCount = int(quint8(data.at(10)));
    if (channelCount > kMaxChannels) {
        result.error = QStringLiteral("通道描述 %1 条，超过上限 %2").arg(channelCount).arg(kMaxChannels);
        return result;
    }
    trace.startTick = readU32Le(data, 11);

    qsizetype pos = kHeaderMinBytes;
    for (int i = 0; i < channelCount; ++i) {
        if (pos + 3 > total) {
            result.error = QStringLiteral("通道表在第 %1 条被截断").arg(i);
            return result;
        }
        const quint8 id = quint8(data.at(pos));
        const quint8 kind = quint8(data.at(pos + 1));
        const int nameBytes = int(quint8(data.at(pos + 2)));
        pos += 3;
        if (id >= kMaxChannels) {
            result.error = QStringLiteral("通道 id %1 超出 0..%2").arg(id).arg(kMaxChannels - 1);
            return result;
        }
        if (trace.channels.contains(id)) {
            result.error = QStringLiteral("通道 id %1 在会话头中重复").arg(id);
            return result;
        }
        if (pos + nameBytes > total) {
            result.error = QStringLiteral("通道 %1 的名称被截断").arg(id);
            return result;
        }
        Channel channel;
        channel.id = id;
        channel.kind = kind;
        channel.name = QString::fromUtf8(data.constData() + pos, nameBytes);
        pos += nameBytes;
        trace.channels.insert(id, channel);
        trace.channelOrder.append(id);
    }

    quint64 t = 0;
    quint64 lastTick = 0;
    quint32 previousTick = trace.startTick;
    quint64 index = 0;
    quint64 dropRecords = 0;
    quint64 droppedTotal = 0;
    quint64 seqLost = 0;
    quint64 rolledLost = 0;
    quint64 recordsRead = 0;
    bool lastWasDrop = false;

    Anchor anchor;
    anchor.previousTick = trace.startTick;

    quint64 framesSinceCancelCheck = 0;
    while (pos < total) {
        if (limits.cancelled && ((++framesSinceCancelCheck & 0xFFFu) == 0) && limits.cancelled()) {
            addAnomaly(trace, limits.maxAnomalies,
                       Anomaly{AnomalyKind::DecodeCancelled, 0, lastTick,
                               QStringLiteral("解码在字节 %1 处被取消").arg(pos)});
            trace.truncated = true;
            trace.decodeError = QStringLiteral("解码已取消");
            break;
        }
        if (recordsRead >= limits.maxRecords) {
            addAnomaly(trace, limits.maxAnomalies,
                       Anomaly{AnomalyKind::RecordLimit, 0, lastTick,
                               QStringLiteral("已处理 %1 条记录，达到上限")
                                   .arg(recordsRead)});
            trace.truncated = true;
            trace.recordLimitReached = true;
            trace.decodeError = QStringLiteral("记录数达到上限 %1，停止解码").arg(limits.maxRecords);
            break;
        }
        if (pos + kFrameBytes > total) {
            const qsizetype tail = total - pos;
            addAnomaly(trace, limits.maxAnomalies,
                       Anomaly{AnomalyKind::TruncatedTail, 0, lastTick,
                               QStringLiteral("尾部剩余 %1 字节，不足 %2 字节定长帧")
                                   .arg(tail)
                                   .arg(kFrameBytes)});
            trace.truncated = true;
            trace.decodeError = QStringLiteral("末尾截断：剩余 %1 字节不足一帧（%2 字节）")
                                    .arg(tail)
                                    .arg(kFrameBytes);
            break;
        }

        const RawFrame frame = readFrame(data, pos);
        const bool reserved = quint8(frame.type) > quint8(RecordType::Seq);
        const bool misplacedDropCount =
            frame.type == RecordType::DropCount && !lastWasDrop;
        const bool implausible =
            !reserved && isTickType(frame.type)
            && quint32(frame.payload - previousTick) >= kMaxPlausibleDelta;

        if (reserved || misplacedDropCount || implausible) {
            const QString reason = reserved
                ? QStringLiteral("保留记录类型 %1").arg(quint8(frame.type))
                : misplacedDropCount
                    ? QStringLiteral("DROPCNT 未紧跟 DROP")
                    : QStringLiteral("相邻 tick 差 ≥ 2^31");
            if (reserved) {
                addAnomaly(trace, limits.maxAnomalies,
                           Anomaly{AnomalyKind::ReservedType, frame.channel, lastTick,
                                   QStringLiteral("字节 %1 处出现 %2，按损坏处理")
                                       .arg(pos)
                                       .arg(reason)});
            } else if (misplacedDropCount) {
                addAnomaly(trace, limits.maxAnomalies,
                           Anomaly{AnomalyKind::DropCountWithoutGap, frame.channel, lastTick,
                                   QStringLiteral("DROPCNT=%1 之前没有 DROP").arg(frame.payload)});
            }

            // A single corrupt frame with intact frame alignment is the common
            // case (reserved type, misplaced DROPCNT, one implausible tick).
            // If every frame after the next boundary parses, skip exactly this
            // frame instead of discarding the records after the SEQ anchor.
            const qsizetype nextFrame = pos + kFrameBytes;
            const qsizetype remainder = total - nextFrame;
            const int remainingFrames = int(remainder / kFrameBytes);
            const int needed = std::min(remainingFrames, kResyncMinRun);
            const bool alignedRecovery =
                remainder >= 0 && (remainder % kFrameBytes) == 0
                && (remainingFrames == 0
                    || runLength(data, nextFrame, needed) == needed);
            if (alignedRecovery) {
                trace.resyncs += 1;
                trace.corruptedBytes += quint64(kFrameBytes);
                addAnomaly(trace, limits.maxAnomalies,
                           Anomaly{AnomalyKind::CorruptedSpan, 0, lastTick,
                                   QStringLiteral("%1；跳过 1 个损坏帧（%2 字节），保持帧对齐")
                                       .arg(reason)
                                       .arg(kFrameBytes)});
                pos = nextFrame;
                lastWasDrop = false;
                continue;
            }

            qsizetype recovered = -1;
            for (qsizetype off = pos + 1; off + kFrameBytes <= total; ++off) {
                if (runLength(data, off, kResyncMinRun) >= kResyncMinRun) {
                    recovered = off;
                    break;
                }
            }
            if (recovered < 0) {
                trace.truncated = true;
                trace.decodeError =
                    QStringLiteral("字节 %1 处损坏（%2），之后找不到连续 %3 帧的重同步点")
                        .arg(pos)
                        .arg(reason)
                        .arg(kResyncMinRun);
                break;
            }

            const quint64 rolled =
                quint64(trace.events.size()) - quint64(anchor.eventCount);
            trace.events.resize(anchor.eventCount);
            trace.gaps.resize(anchor.gapCount);
            trace.seqMarks.resize(anchor.seqCount);
            t = anchor.t;
            previousTick = anchor.previousTick;
            lastTick = anchor.lastTick;
            index = quint64(anchor.eventCount);
            dropRecords = anchor.dropRecords;
            droppedTotal = anchor.droppedTotal;
            seqLost = anchor.seqLost;
            rolledLost = anchor.rolledLost + rolled;
            trace.lostInTransit = seqLost + rolledLost;
            trace.resyncs += 1;
            trace.corruptedBytes += quint64(recovered - pos);
            addAnomaly(trace, limits.maxAnomalies,
                       Anomaly{AnomalyKind::CorruptedSpan, 0, lastTick,
                               QStringLiteral("%1；丢弃 %2 字节，回滚 %3 条记录后于字节 %4 重同步")
                                   .arg(reason)
                                   .arg(recovered - pos)
                                   .arg(rolled)
                                   .arg(recovered)});
            pos = recovered;
            lastWasDrop = false;
            continue;
        }

        ++recordsRead;
        pos += kFrameBytes;
        lastWasDrop = false;

        switch (frame.type) {
        case RecordType::Instant:
        case RecordType::Begin:
        case RecordType::End: {
            const quint32 delta = quint32(frame.payload - previousTick);
            previousTick = frame.payload;
            t += delta;
            Event event;
            event.index = index++;
            event.type = frame.type;
            event.channel = frame.channel;
            event.t = t;
            trace.events.append(event);
            lastTick = t;
            break;
        }
        case RecordType::Drop: {
            const quint32 delta = quint32(frame.payload - previousTick);
            previousTick = frame.payload;
            t += delta;
            Gap gap;
            gap.start = lastTick;
            gap.end = t;
            gap.dropped = 0;
            trace.gaps.append(gap);
            lastTick = t;
            dropRecords += 1;
            lastWasDrop = true;
            break;
        }
        case RecordType::DropCount: {
            droppedTotal += frame.payload;
            if (!trace.gaps.isEmpty()) {
                trace.gaps.last().dropped += frame.payload;
            } else {
                addAnomaly(trace, limits.maxAnomalies,
                           Anomaly{AnomalyKind::DropCountWithoutGap, frame.channel, lastTick,
                                   QStringLiteral("DROPCNT=%1 之前没有 DROP").arg(frame.payload)});
            }
            break;
        }
        case RecordType::Seq: {
            const quint64 written = frame.payload;
            // Rolled-back records were written by the MCU, so they count as
            // accounted for (they are already part of rolledLost).
            const quint64 accounted = index + dropRecords + rolledLost;
            const quint64 cumulative = written > accounted ? written - accounted : 0;
            if (cumulative > seqLost) {
                const quint64 added = cumulative - seqLost;
                seqLost = cumulative;
                trace.lostInTransit = seqLost + rolledLost;
                addAnomaly(trace, limits.maxAnomalies,
                           Anomaly{AnomalyKind::SeqGap, 0, lastTick,
                                   QStringLiteral("传输层新增丢失 %1 条（SEQ=%2，已记账=%3）")
                                       .arg(added)
                                       .arg(written)
                                       .arg(accounted)});
            }
            trace.seqMarks.append(SeqMark{lastTick, index + dropRecords + seqLost + rolledLost,
                                          written});
            // Records after this SEQ are only trusted until the next damage.
            anchor.eventCount = trace.events.size();
            anchor.gapCount = trace.gaps.size();
            anchor.seqCount = trace.seqMarks.size();
            anchor.t = t;
            anchor.previousTick = previousTick;
            anchor.lastTick = lastTick;
            anchor.droppedTotal = droppedTotal;
            anchor.dropRecords = dropRecords;
            anchor.seqLost = seqLost;
            anchor.rolledLost = rolledLost;
            break;
        }
        }
    }

    trace.framesRead = recordsRead;
    trace.dropRecords = dropRecords;
    trace.droppedTotal = droppedTotal;
    trace.lostInTransit = seqLost + rolledLost;
    trace.rolledBackRecords = rolledLost;
    trace.lastTick = lastTick;
    result.ok = true;
    return result;
}

} // namespace egt::tsprof
