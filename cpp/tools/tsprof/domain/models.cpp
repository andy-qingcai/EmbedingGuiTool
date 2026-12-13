#include "tools/tsprof/domain/models.h"

namespace egt::tsprof {

QString Trace::channelName(quint8 id) const
{
    const auto it = channels.constFind(id);
    if (it != channels.constEnd() && !it->name.isEmpty()) {
        return it->name;
    }
    return QStringLiteral("chan%1").arg(id);
}

quint8 Trace::channelKind(quint8 id) const
{
    const auto it = channels.constFind(id);
    return it != channels.constEnd() ? it->kind : quint8(0);
}

QString anomalyKindKey(AnomalyKind kind)
{
    switch (kind) {
    case AnomalyKind::EndWithoutBegin:
        return QStringLiteral("end_without_begin");
    case AnomalyKind::UnclosedBegin:
        return QStringLiteral("unclosed_begin");
    case AnomalyKind::ReservedType:
        return QStringLiteral("reserved_type");
    case AnomalyKind::CorruptedSpan:
        return QStringLiteral("corrupted_span");
    case AnomalyKind::DropCountWithoutGap:
        return QStringLiteral("dropcnt_without_gap");
    case AnomalyKind::SeqGap:
        return QStringLiteral("seq_gap");
    case AnomalyKind::SpanCrossesGap:
        return QStringLiteral("span_crosses_gap");
    case AnomalyKind::RecordLimit:
        return QStringLiteral("record_limit");
    case AnomalyKind::TruncatedTail:
        return QStringLiteral("truncated_tail");
    case AnomalyKind::DecodeCancelled:
        return QStringLiteral("decode_cancelled");
    }
    return QStringLiteral("unknown");
}

QString anomalyKindLabel(AnomalyKind kind)
{
    switch (kind) {
    case AnomalyKind::EndWithoutBegin:
        return QStringLiteral("END 无 BEGIN");
    case AnomalyKind::UnclosedBegin:
        return QStringLiteral("BEGIN 未关闭");
    case AnomalyKind::ReservedType:
        return QStringLiteral("保留类型");
    case AnomalyKind::CorruptedSpan:
        return QStringLiteral("损坏区段");
    case AnomalyKind::DropCountWithoutGap:
        return QStringLiteral("DROPCNT 无 DROP");
    case AnomalyKind::SeqGap:
        return QStringLiteral("SEQ 缺口");
    case AnomalyKind::SpanCrossesGap:
        return QStringLiteral("区间跨丢包");
    case AnomalyKind::RecordLimit:
        return QStringLiteral("记录上限");
    case AnomalyKind::TruncatedTail:
        return QStringLiteral("尾部截断");
    case AnomalyKind::DecodeCancelled:
        return QStringLiteral("解码取消");
    }
    return QStringLiteral("未知异常");
}

} // namespace egt::tsprof
