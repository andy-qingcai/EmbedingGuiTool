#include "tools/hci/domain/Btsnoop.h"

#include <QtGlobal>

#include <algorithm>

namespace egt::hci {
namespace {

char byteAt(const QByteArray &data, qint64 offset)
{
    return data.at(static_cast<qsizetype>(offset));
}

quint32 readU32(const QByteArray &data, qint64 offset)
{
    const auto *p = reinterpret_cast<const uchar *>(data.constData() + offset);
    return (quint32(p[0]) << 24) | (quint32(p[1]) << 16) | (quint32(p[2]) << 8)
        | quint32(p[3]);
}

quint64 readU64(const QByteArray &data, qint64 offset)
{
    quint64 value = 0;
    for (int i = 0; i < 8; ++i) {
        value = (value << 8) | quint64(static_cast<uchar>(byteAt(data, offset + i)));
    }
    return value;
}

QString magicText(const QByteArray &bytes)
{
    QString text;
    for (char byte : bytes) {
        if (text.isEmpty()) {
            text += QStringLiteral("%1").arg(int(static_cast<uchar>(byte)), 2, 16, QLatin1Char('0'));
        } else {
            text += QLatin1Char(' ')
                + QStringLiteral("%1").arg(int(static_cast<uchar>(byte)), 2, 16, QLatin1Char('0'));
        }
    }
    return text;
}

/// Whether a record header at `offset` is plausible (and its data fits).
bool looksLikeRecord(const QByteArray &data, qint64 offset)
{
    const qint64 remaining = data.size() - offset;
    if (remaining == 0) {
        return true; // a header timestamp with no records after it
    }
    if (remaining < kRecordHeaderBytes) {
        return false;
    }
    const quint32 original = readU32(data, offset);
    const quint32 included = readU32(data, offset + 4);
    const quint32 flags = readU32(data, offset + 8);
    if (original == 0 || original > quint32(kMaxRecordBytes)) {
        return false;
    }
    if (included > original || (flags & ~kKnownFlags) != 0) {
        return false;
    }
    if (remaining < kRecordHeaderBytes + qint64(included)) {
        return false;
    }
    return true;
}

/// Where the first record starts: 16 for a plain header, 24 with the ISO time.
qint64 detectRecordsOffset(const QByteArray &data)
{
    if (data.size() <= kFileHeaderBytes) {
        return kFileHeaderBytes;
    }
    if (looksLikeRecord(data, kFileHeaderBytes)) {
        return kFileHeaderBytes;
    }
    const qint64 withTime = kFileHeaderBytes + kIsoTimeBytes;
    static const QByteArray zeros(kIsoTimeBytes, '\0');
    if (data.size() >= withTime && data.mid(kFileHeaderBytes, kIsoTimeBytes) != zeros
        && looksLikeRecord(data, withTime)) {
        return withTime;
    }
    return kFileHeaderBytes;
}

} // namespace

qint64 toUnixUs(quint64 timestampUs)
{
    return static_cast<qint64>(timestampUs) - static_cast<qint64>(kYearZeroToUnixUs);
}

QString BtsnoopHeader::datalinkText() const
{
    if (isH4()) {
        return QStringLiteral("%1（HCI UART H4）").arg(datalink);
    }
    return QStringLiteral("%1（未知链路类型，仍按 H4 尝试解析）").arg(datalink);
}

std::optional<qint64> BtsnoopHeader::isoTimestampUnixUs() const
{
    if (!isoTimestampUs.has_value()) {
        return std::nullopt;
    }
    return toUnixUs(*isoTimestampUs);
}

std::optional<quint8> BtsnoopRecord::packetType() const
{
    if (payload.isEmpty()) {
        return std::nullopt;
    }
    return static_cast<quint8>(payload.at(0));
}

std::optional<BtsnoopRecord> BtsnoopLog::record(int index) const
{
    if (index < 0 || index >= size()) {
        return std::nullopt;
    }
    const qint64 offset = m_offsets.at(index);
    const quint32 length = m_lengths.at(index);
    BtsnoopRecord record;
    record.index = index;
    record.timestampUs = m_timestamps.at(index);
    record.originalLength = m_originals.at(index);
    record.includedLength = length;
    record.flags = m_flags.at(index);
    record.cumulativeDrops = m_drops.at(index);
    record.payload = m_data.mid(offset, length);
    return record;
}

QString BtsnoopLog::sourceFile(int index) const
{
    if (index < 0 || index >= m_files.size()) {
        return {};
    }
    return m_files.at(index);
}

void BtsnoopLog::appendLog(const BtsnoopLog &other, const QString &fileName)
{
    if (size() == 0) {
        m_header = other.m_header;
    }
    for (int index = 0; index < other.size(); ++index) {
        const auto record = other.record(index);
        if (!record.has_value()) {
            continue;
        }
        const qint64 offset = m_data.size();
        m_data.append(record->payload);
        m_offsets.append(static_cast<qint32>(offset));
        m_lengths.append(record->includedLength);
        m_originals.append(record->originalLength);
        m_flags.append(record->flags);
        m_drops.append(record->cumulativeDrops);
        m_timestamps.append(record->timestampUs);
        m_files.append(fileName);
    }
    const BtsnoopStats &stats = other.stats();
    m_stats.total += stats.total;
    m_stats.commands += stats.commands;
    m_stats.events += stats.events;
    m_stats.acl += stats.acl;
    m_stats.sco += stats.sco;
    m_stats.iso += stats.iso;
    m_stats.unknown += stats.unknown;
    m_stats.drops = std::max(m_stats.drops, stats.drops);
    if (stats.firstTimestampUs.has_value()) {
        if (!m_stats.firstTimestampUs.has_value()
            || *stats.firstTimestampUs < *m_stats.firstTimestampUs) {
            m_stats.firstTimestampUs = stats.firstTimestampUs;
        }
    }
    if (stats.lastTimestampUs.has_value()) {
        if (!m_stats.lastTimestampUs.has_value()
            || *stats.lastTimestampUs > *m_stats.lastTimestampUs) {
            m_stats.lastTimestampUs = stats.lastTimestampUs;
        }
    }
    if (!other.error().isEmpty()) {
        if (!m_error.isEmpty()) {
            m_error += QStringLiteral("；");
        }
        m_error += fileName + QStringLiteral(": ") + other.error();
    }
}

std::optional<quint8> BtsnoopLog::packetType(int index) const
{
    if (index < 0 || index >= size()) {
        return std::nullopt;
    }
    const quint32 length = m_lengths.at(index);
    if (length == 0) {
        return std::nullopt;
    }
    return static_cast<quint8>(m_data.at(m_offsets.at(index)));
}

quint32 BtsnoopLog::flags(int index) const
{
    return m_flags.at(index);
}

bool BtsnoopLog::sent(int index) const
{
    return (m_flags.at(index) & kFlagSent) != 0;
}

quint64 BtsnoopLog::timestampUs(int index) const
{
    return m_timestamps.at(index);
}

BtsnoopParseResult parseBtsnoop(const QByteArray &data,
                                const std::function<bool(int, qint64)> &progress,
                                int progressEvery)
{
    BtsnoopParseResult result;
    const qint64 size = data.size();
    if (size < kFileHeaderBytes) {
        result.error = QStringLiteral("文件太短：%1 字节，连 btsnoop 文件头（%2 字节）都不够")
                           .arg(size)
                           .arg(kFileHeaderBytes);
        return result;
    }
    static const QByteArray magic = QByteArrayLiteral("btsnoop\0");
    if (data.left(magic.size()) != magic) {
        result.error = QStringLiteral("不是 btsnoop 文件：文件头是 %1（十六进制），应为 %2")
                           .arg(magicText(data.left(magic.size())), magicText(magic));
        return result;
    }
    const quint32 version = readU32(data, 8);
    if (version != kSupportedVersion) {
        result.error = QStringLiteral("不支持的 btsnoop 版本 %1（只支持 %2）")
                           .arg(version)
                           .arg(kSupportedVersion);
        return result;
    }
    const quint32 datalink = readU32(data, 12);

    qint64 offset = detectRecordsOffset(data);
    std::optional<quint64> isoTimestampUs;
    if (offset > kFileHeaderBytes) {
        isoTimestampUs = readU64(data, kFileHeaderBytes);
    }

    BtsnoopHeader header;
    header.version = version;
    header.datalink = datalink;
    header.isoTimestampUs = isoTimestampUs;

    QVector<qint32> offsets;
    QVector<quint32> lengths;
    QVector<quint32> originals;
    QVector<quint32> flags;
    QVector<quint32> drops;
    QVector<quint64> timestamps;

    int commands = 0;
    int events = 0;
    int acl = 0;
    int sco = 0;
    int iso = 0;
    int unknown = 0;
    quint32 maxDrops = 0;
    std::optional<qint64> firstTs;
    std::optional<qint64> lastTs;
    QString damage;
    bool cancelled = false;
    const int step = std::max(progressEvery, 1);

    while (offset < size) {
        const int index = int(offsets.size());
        const qint64 remaining = size - offset;
        if (remaining < kRecordHeaderBytes) {
            damage = QStringLiteral("第 %1 条记录不完整（文件偏移 %2）：需要 %3 字节的记录头，只剩 %4 字节")
                         .arg(index)
                         .arg(offset)
                         .arg(kRecordHeaderBytes)
                         .arg(remaining);
            break;
        }
        const quint32 original = readU32(data, offset);
        const quint32 included = readU32(data, offset + 4);
        const quint32 recordFlags = readU32(data, offset + 8);
        const quint32 cumulative = readU32(data, offset + 12);
        const quint64 timestamp = readU64(data, offset + 16);

        if (original > quint32(kMaxRecordBytes)) {
            damage = QStringLiteral(
                         "第 %1 条记录（文件偏移 %2）的 original_length=%3 超过上限 %4，文件可能已损坏")
                         .arg(index)
                         .arg(offset)
                         .arg(original)
                         .arg(kMaxRecordBytes);
            break;
        }
        if (included > original) {
            damage = QStringLiteral(
                         "第 %1 条记录（文件偏移 %2）的 included_length=%3 大于 original_length=%4")
                         .arg(index)
                         .arg(offset)
                         .arg(included)
                         .arg(original);
            break;
        }
        const qint64 end = offset + kRecordHeaderBytes + qint64(included);
        if (end > size) {
            const qint64 available = size - offset - kRecordHeaderBytes;
            damage = QStringLiteral(
                         "第 %1 条记录不完整（文件偏移 %2）：记录头声明 %3 字节数据，文件只剩 %4 字节")
                         .arg(index)
                         .arg(offset)
                         .arg(included)
                         .arg(available);
            break;
        }

        const qint64 payloadStart = offset + kRecordHeaderBytes;
        if (included != 0) {
            const auto packetType = static_cast<quint8>(data.at(payloadStart));
            switch (packetType) {
            case 0x01:
                ++commands;
                break;
            case 0x02:
                ++acl;
                break;
            case 0x03:
                ++sco;
                break;
            case 0x04:
                ++events;
                break;
            case 0x05:
                ++iso;
                break;
            default:
                ++unknown;
                break;
            }
        } else {
            ++unknown;
        }

        offsets.append(static_cast<qint32>(payloadStart));
        lengths.append(included);
        originals.append(original);
        flags.append(recordFlags);
        drops.append(cumulative);
        timestamps.append(timestamp);
        if (cumulative > maxDrops) {
            maxDrops = cumulative;
        }
        const qint64 unixUs = toUnixUs(timestamp);
        if (!firstTs.has_value()) {
            firstTs = unixUs;
        }
        lastTs = unixUs;

        offset = end;
        if (progress && (offsets.size() % step) == 0) {
            if (!progress(int(offsets.size()), offset)) {
                cancelled = true;
                break;
            }
        }
    }

    BtsnoopStats stats;
    stats.total = int(offsets.size());
    stats.commands = commands;
    stats.events = events;
    stats.acl = acl;
    stats.sco = sco;
    stats.iso = iso;
    stats.unknown = unknown;
    stats.drops = maxDrops;
    stats.firstTimestampUs = firstTs;
    stats.lastTimestampUs = lastTs;

    result.ok = true;
    result.cancelled = cancelled;
    result.error = damage;
    result.log.m_header = header;
    result.log.m_data = data;
    result.log.m_offsets = offsets;
    result.log.m_lengths = lengths;
    result.log.m_originals = originals;
    result.log.m_flags = flags;
    result.log.m_drops = drops;
    result.log.m_timestamps = timestamps;
    result.log.m_stats = stats;
    result.log.m_error = damage;
    return result;
}

} // namespace egt::hci
