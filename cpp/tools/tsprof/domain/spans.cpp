#include "tools/tsprof/domain/spans.h"

#include "tools/tsprof/domain/stats.h"

#include <QHash>
#include <QList>
#include <QSet>

#include <algorithm>
#include <utility>

namespace egt::tsprof {
namespace {

void pushAnomaly(SpanBuild &build, int maxAnomalies, Anomaly anomaly)
{
    if (int(build.anomalies.size()) >= maxAnomalies) {
        build.suppressed += 1;
        return;
    }
    build.anomalies.append(std::move(anomaly));
}

QString spanDetail(const Span &span, const Gap &gap)
{
    return QStringLiteral("区间 [%1, %2] 跨越丢包窗口 [%3, %4]（丢弃 %5 条），时长不可信")
        .arg(span.begin)
        .arg(span.end)
        .arg(gap.start)
        .arg(gap.end)
        .arg(gap.dropped);
}

} // namespace

SpanBuild buildSpans(const Trace &trace, int maxAnomalies)
{
    SpanBuild build;
    QHash<quint8, QVector<quint64>> openBegins;

    for (const Event &event : trace.events) {
        if (event.type == RecordType::Begin) {
            openBegins[event.channel].append(event.t);
        } else if (event.type == RecordType::End) {
            auto stack = openBegins.find(event.channel);
            if (stack != openBegins.end() && !stack->isEmpty()) {
                Span span;
                span.channel = event.channel;
                span.begin = stack->takeLast();
                span.end = event.t;
                build.spans.append(span);
            } else {
                pushAnomaly(build, maxAnomalies,
                            Anomaly{AnomalyKind::EndWithoutBegin, event.channel, event.t,
                                    QStringLiteral("t=%1 的 END 没有配对的 BEGIN")
                                        .arg(event.t)});
            }
        }
    }

    QList<quint8> openChannels = openBegins.keys();
    std::sort(openChannels.begin(), openChannels.end());
    for (const quint8 channel : openChannels) {
        const QVector<quint64> &stack = openBegins[channel];
        for (const quint64 begin : stack) {
            pushAnomaly(build, maxAnomalies,
                        Anomaly{AnomalyKind::UnclosedBegin, channel, begin,
                                QStringLiteral("t=%1 的 BEGIN 到流结束仍未关闭").arg(begin)});
        }
    }

    for (Span &span : build.spans) {
        auto it = std::upper_bound(trace.gaps.cbegin(), trace.gaps.cend(), span.end,
                                   [](quint64 end, const Gap &gap) { return end < gap.start; });
        if (it != trace.gaps.cbegin()) {
            --it;
            if (it->start < span.end && it->end > span.begin) {
                span.corrupted = true;
                build.corruptedSpans += 1;
                pushAnomaly(build, maxAnomalies,
                            Anomaly{AnomalyKind::SpanCrossesGap, span.channel, span.end,
                                    spanDetail(span, *it)});
            }
        }
    }

    return build;
}

Analysis analyze(Trace trace, int maxAnomalies)
{
    Analysis analysis;
    analysis.trace = std::move(trace);

    const int remaining = std::max(0, maxAnomalies - int(analysis.trace.anomalies.size()));
    SpanBuild built = buildSpans(analysis.trace, remaining);
    analysis.spans = std::move(built.spans);
    analysis.corruptedSpans = built.corruptedSpans;
    analysis.suppressedAnomalies = analysis.trace.suppressedAnomalies + built.suppressed;

    analysis.anomalies = analysis.trace.anomalies;
    analysis.anomalies.append(built.anomalies);

    // Per-channel summary in session-header order, then any channel that only
    // appears in records.
    QMap<quint8, ChannelStat> summary;
    QVector<quint8> order;
    QSet<quint8> ordered;
    for (const quint8 id : analysis.trace.channelOrder) {
        const auto source = analysis.trace.channels.constFind(id);
        if (source == analysis.trace.channels.constEnd() || ordered.contains(id)) {
            continue;
        }
        ChannelStat stat;
        stat.id = id;
        stat.name = analysis.trace.channelName(id);
        stat.kind = source->kind;
        stat.declared = true;
        summary.insert(id, stat);
        order.append(id);
        ordered.insert(id);
    }
    for (const Event &event : analysis.trace.events) {
        auto it = summary.find(event.channel);
        if (it == summary.end()) {
            ChannelStat stat;
            stat.id = event.channel;
            stat.name = analysis.trace.channelName(event.channel);
            stat.kind = analysis.trace.channelKind(event.channel);
            stat.declared = analysis.trace.hasChannel(event.channel);
            it = summary.insert(event.channel, stat);
            order.append(event.channel);
            ordered.insert(event.channel);
        }
        switch (event.type) {
        case RecordType::Instant:
            it->instant += 1;
            break;
        case RecordType::Begin:
            it->begin += 1;
            break;
        case RecordType::End:
            it->end += 1;
            break;
        default:
            break;
        }
    }
    for (const Span &span : analysis.spans) {
        auto it = summary.find(span.channel);
        if (it == summary.end()) {
            ChannelStat stat;
            stat.id = span.channel;
            stat.name = analysis.trace.channelName(span.channel);
            stat.kind = analysis.trace.channelKind(span.channel);
            stat.declared = analysis.trace.hasChannel(span.channel);
            it = summary.insert(span.channel, stat);
            order.append(span.channel);
            ordered.insert(span.channel);
        }
        it->spans += 1;
        if (span.corrupted) {
            it->corruptedSpans += 1;
        }
    }
    for (const Anomaly &anomaly : analysis.anomalies) {
        auto it = summary.find(anomaly.channel);
        if (it != summary.end()) {
            it->anomalies += 1;
        }
    }
    // Defensive: every summary row must be emitted exactly once, in order.
    for (auto it = summary.cbegin(); it != summary.cend(); ++it) {
        if (!ordered.contains(it.key())) {
            order.append(it.key());
        }
    }
    for (const quint8 id : order) {
        const auto it = summary.constFind(id);
        if (it != summary.constEnd()) {
            analysis.channels.append(*it);
        }
    }

    // Duration statistics per channel, excluding gap-inflated spans.
    QMap<quint8, QVector<quint64>> durations;
    QMap<quint8, quint64> corrupted;
    for (const Span &span : analysis.spans) {
        if (span.corrupted) {
            corrupted[span.channel] += 1;
        } else {
            durations[span.channel].append(span.duration());
        }
    }
    QMap<quint8, bool> spanChannels;
    for (const Span &span : analysis.spans) {
        spanChannels.insert(span.channel, true);
    }
    for (auto it = spanChannels.cbegin(); it != spanChannels.cend(); ++it) {
        SpanStat stat;
        stat.channel = it.key();
        stat.name = analysis.trace.channelName(it.key());
        stat.stats = describe(durations.value(it.key()));
        stat.corrupted = corrupted.value(it.key(), 0);
        analysis.spanStats.append(stat);
    }

    return analysis;
}

} // namespace egt::tsprof
