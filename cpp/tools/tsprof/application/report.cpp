#include "tools/tsprof/application/report.h"

#include "tools/tsprof/domain/protocol.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>

#include <algorithm>

namespace egt::tsprof {
namespace {

QString csvField(const QString &value)
{
    if (value.contains(QLatin1Char(',')) || value.contains(QLatin1Char('"'))
        || value.contains(QLatin1Char('\n')) || value.contains(QLatin1Char('\r'))) {
        QString escaped = value;
        escaped.replace(QLatin1String("\""), QLatin1String("\"\""));
        return QStringLiteral("\"%1\"").arg(escaped);
    }
    return value;
}

/// Duration in seconds as a decimal string; ticks are bounded well below 2^53,
/// so a double keeps every printed digit meaningful.
QString secondsText(quint64 ticks, quint32 tickHz)
{
    if (tickHz == 0) {
        return QStringLiteral("0");
    }
    return QString::number(double(ticks) / double(tickHz), 'f', 9);
}

QJsonObject statsObject(const Stats &stats)
{
    QJsonObject object;
    object.insert(QStringLiteral("count"), QJsonValue(static_cast<qint64>(stats.count)));
    object.insert(QStringLiteral("total"), QJsonValue(static_cast<qint64>(stats.total)));
    object.insert(QStringLiteral("min"), QJsonValue(static_cast<qint64>(stats.min)));
    object.insert(QStringLiteral("max"), QJsonValue(static_cast<qint64>(stats.max)));
    object.insert(QStringLiteral("mean"), stats.mean);
    object.insert(QStringLiteral("stddev"), stats.stddev);
    object.insert(QStringLiteral("p50"), stats.p50);
    object.insert(QStringLiteral("p95"), stats.p95);
    object.insert(QStringLiteral("p99"), stats.p99);
    return object;
}

} // namespace

QString spansCsvHeader()
{
    return QStringLiteral(
               "channel,channel_name,begin_tick,end_tick,duration_ticks,duration_seconds,status\n");
}

QString spanCsvRow(const Analysis &analysis, const Span &span)
{
    const QString status = span.corrupted ? QStringLiteral("crosses_gap")
                                          : QStringLiteral("ok");
    return QStringList{
               QString::number(span.channel),
               csvField(analysis.trace.channelName(span.channel)),
               QString::number(span.begin),
               QString::number(span.end),
               QString::number(span.duration()),
               secondsText(span.duration(), analysis.trace.tickHz),
               status,
           }
        .join(QLatin1Char(','))
        + QLatin1Char('\n');
}

QJsonDocument analysisToJson(const Analysis &analysis, const QString &sourcePath, int maxSpans)
{
    const Trace &trace = analysis.trace;
    QJsonObject root;
    root.insert(QStringLiteral("protocol"), QStringLiteral("TSTRP"));
    root.insert(QStringLiteral("version"), int(kVersion));
    root.insert(QStringLiteral("source"), sourcePath);
    root.insert(QStringLiteral("tick_hz"), QJsonValue(static_cast<qint64>(trace.tickHz)));
    root.insert(QStringLiteral("flags"), QJsonValue(int(trace.flags)));
    root.insert(QStringLiteral("cycle_counter"), (trace.flags & kFlagCycleCounter) != 0);
    root.insert(QStringLiteral("start_tick"), QJsonValue(static_cast<qint64>(trace.startTick)));
    root.insert(QStringLiteral("duration_ticks"), QJsonValue(static_cast<qint64>(trace.lastTick)));
    root.insert(QStringLiteral("duration_seconds"), secondsText(trace.lastTick, trace.tickHz).toDouble());

    QJsonObject counts;
    quint64 instant = 0;
    quint64 begins = 0;
    quint64 ends = 0;
    for (const Event &event : trace.events) {
        switch (event.type) {
        case RecordType::Instant:
            instant += 1;
            break;
        case RecordType::Begin:
            begins += 1;
            break;
        case RecordType::End:
            ends += 1;
            break;
        default:
            break;
        }
    }
    counts.insert(QStringLiteral("frames_read"), QJsonValue(static_cast<qint64>(trace.framesRead)));
    counts.insert(QStringLiteral("events"), QJsonValue(static_cast<qint64>(trace.events.size())));
    counts.insert(QStringLiteral("instant"), QJsonValue(static_cast<qint64>(instant)));
    counts.insert(QStringLiteral("begin"), QJsonValue(static_cast<qint64>(begins)));
    counts.insert(QStringLiteral("end"), QJsonValue(static_cast<qint64>(ends)));
    counts.insert(QStringLiteral("spans"), QJsonValue(static_cast<qint64>(analysis.spans.size())));
    counts.insert(QStringLiteral("corrupted_spans"),
                  QJsonValue(static_cast<qint64>(analysis.corruptedSpans)));
    counts.insert(QStringLiteral("drop_records"),
                  QJsonValue(static_cast<qint64>(trace.dropRecords)));
    counts.insert(QStringLiteral("dropped_total"),
                  QJsonValue(static_cast<qint64>(trace.droppedTotal)));
    counts.insert(QStringLiteral("gaps"), QJsonValue(static_cast<qint64>(trace.gaps.size())));
    counts.insert(QStringLiteral("lost_in_transit"),
                  QJsonValue(static_cast<qint64>(trace.lostInTransit)));
    counts.insert(QStringLiteral("rolled_back_records"),
                  QJsonValue(static_cast<qint64>(trace.rolledBackRecords)));
    counts.insert(QStringLiteral("anomalies"),
                  QJsonValue(static_cast<qint64>(analysis.anomalies.size())));
    counts.insert(QStringLiteral("suppressed_anomalies"),
                  QJsonValue(static_cast<qint64>(analysis.suppressedAnomalies)));
    counts.insert(QStringLiteral("resyncs"), QJsonValue(static_cast<qint64>(trace.resyncs)));
    counts.insert(QStringLiteral("corrupted_bytes"),
                  QJsonValue(static_cast<qint64>(trace.corruptedBytes)));
    root.insert(QStringLiteral("counts"), counts);

    QJsonObject decode;
    decode.insert(QStringLiteral("error"), trace.decodeError);
    decode.insert(QStringLiteral("truncated"), trace.truncated);
    decode.insert(QStringLiteral("record_limit_reached"), trace.recordLimitReached);
    root.insert(QStringLiteral("decode"), decode);

    QJsonArray channels;
    for (const ChannelStat &channel : analysis.channels) {
        QJsonObject object;
        object.insert(QStringLiteral("id"), int(channel.id));
        object.insert(QStringLiteral("name"), channel.name);
        object.insert(QStringLiteral("kind"), int(channel.kind));
        object.insert(QStringLiteral("kind_text"), channelKindLabel(channel.kind));
        object.insert(QStringLiteral("declared"), channel.declared);
        object.insert(QStringLiteral("events"), QJsonValue(static_cast<qint64>(channel.events())));
        object.insert(QStringLiteral("instant"), QJsonValue(static_cast<qint64>(channel.instant)));
        object.insert(QStringLiteral("begin"), QJsonValue(static_cast<qint64>(channel.begin)));
        object.insert(QStringLiteral("end"), QJsonValue(static_cast<qint64>(channel.end)));
        object.insert(QStringLiteral("spans"), QJsonValue(static_cast<qint64>(channel.spans)));
        object.insert(QStringLiteral("corrupted_spans"),
                      QJsonValue(static_cast<qint64>(channel.corruptedSpans)));
        object.insert(QStringLiteral("anomalies"),
                      QJsonValue(static_cast<qint64>(channel.anomalies)));
        channels.append(object);
    }
    root.insert(QStringLiteral("channels"), channels);

    QJsonArray stats;
    for (const SpanStat &spanStat : analysis.spanStats) {
        QJsonObject object = statsObject(spanStat.stats);
        object.insert(QStringLiteral("channel"), int(spanStat.channel));
        object.insert(QStringLiteral("name"), spanStat.name);
        object.insert(QStringLiteral("corrupted"), QJsonValue(static_cast<qint64>(spanStat.corrupted)));
        stats.append(object);
    }
    root.insert(QStringLiteral("stats"), stats);

    QJsonArray gaps;
    for (const Gap &gap : trace.gaps) {
        QJsonObject object;
        object.insert(QStringLiteral("start"), QJsonValue(static_cast<qint64>(gap.start)));
        object.insert(QStringLiteral("end"), QJsonValue(static_cast<qint64>(gap.end)));
        object.insert(QStringLiteral("dropped"), QJsonValue(static_cast<qint64>(gap.dropped)));
        gaps.append(object);
    }
    root.insert(QStringLiteral("gaps"), gaps);

    QJsonArray seqMarks;
    for (const SeqMark &mark : trace.seqMarks) {
        QJsonObject object;
        object.insert(QStringLiteral("t"), QJsonValue(static_cast<qint64>(mark.t)));
        object.insert(QStringLiteral("accounted"), QJsonValue(static_cast<qint64>(mark.accounted)));
        object.insert(QStringLiteral("written"), QJsonValue(static_cast<qint64>(mark.written)));
        seqMarks.append(object);
    }
    root.insert(QStringLiteral("seq_marks"), seqMarks);

    QJsonArray anomalies;
    for (const Anomaly &anomaly : analysis.anomalies) {
        QJsonObject object;
        object.insert(QStringLiteral("kind"), anomalyKindKey(anomaly.kind));
        object.insert(QStringLiteral("label"), anomalyKindLabel(anomaly.kind));
        object.insert(QStringLiteral("channel"), int(anomaly.channel));
        object.insert(QStringLiteral("channel_name"), trace.channelName(anomaly.channel));
        object.insert(QStringLiteral("t"), QJsonValue(static_cast<qint64>(anomaly.t)));
        object.insert(QStringLiteral("detail"), anomaly.detail);
        anomalies.append(object);
    }
    root.insert(QStringLiteral("anomalies"), anomalies);

    const int limit = std::max(0, maxSpans);
    const int spanCount = int(analysis.spans.size());
    QJsonArray spans;
    for (int i = 0; i < std::min(spanCount, limit); ++i) {
        const Span &span = analysis.spans.at(qsizetype(i));
        QJsonObject object;
        object.insert(QStringLiteral("channel"), int(span.channel));
        object.insert(QStringLiteral("channel_name"), trace.channelName(span.channel));
        object.insert(QStringLiteral("begin"), QJsonValue(static_cast<qint64>(span.begin)));
        object.insert(QStringLiteral("end"), QJsonValue(static_cast<qint64>(span.end)));
        object.insert(QStringLiteral("duration"), QJsonValue(static_cast<qint64>(span.duration())));
        object.insert(QStringLiteral("corrupted"), span.corrupted);
        spans.append(object);
    }
    root.insert(QStringLiteral("spans"), spans);
    root.insert(QStringLiteral("spans_total"), spanCount);
    root.insert(QStringLiteral("spans_truncated"), spanCount > limit);

    return QJsonDocument(root);
}

} // namespace egt::tsprof
