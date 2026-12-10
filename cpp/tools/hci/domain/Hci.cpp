#include "tools/hci/domain/Hci.h"

#include <QPair>
#include <QStringList>

#include <algorithm>

namespace egt::hci {
namespace {

constexpr int kCommandHeaderBytes = 4;
constexpr int kAclHeaderBytes = 5;
constexpr int kScoHeaderBytes = 4;
constexpr int kIsoHeaderBytes = 4;

QString hexNumber(int value, int width)
{
    return QStringLiteral("0x") + QString::number(value, 16).rightJustified(width, QLatin1Char('0'));
}

std::optional<int> byteAt(QByteArrayView view, qsizetype offset)
{
    if (view.size() <= offset) {
        return std::nullopt;
    }
    return int(static_cast<uchar>(view.at(offset)));
}

std::optional<int> le16(QByteArrayView view, qsizetype offset)
{
    if (view.size() < offset + 2) {
        return std::nullopt;
    }
    return int(static_cast<uchar>(view.at(offset)))
        | (int(static_cast<uchar>(view.at(offset + 1))) << 8);
}

QString hexBytes(QByteArrayView view)
{
    QStringList parts;
    parts.reserve(view.size());
    for (char byte : view) {
        parts.append(QStringLiteral("%1").arg(int(static_cast<uchar>(byte)), 2, 16, QLatin1Char('0')));
    }
    return parts.join(QLatin1Char(' '));
}

/// An HCI address (LSB first on the wire) as `AA:BB:CC:DD:EE:FF`.
QString addressText(QByteArrayView view)
{
    QStringList parts;
    parts.reserve(view.size());
    for (qsizetype i = view.size() - 1; i >= 0; --i) {
        parts.append(QStringLiteral("%1")
                         .arg(int(static_cast<uchar>(view.at(i))), 2, 16, QLatin1Char('0'))
                         .toUpper());
    }
    return parts.join(QLatin1Char(':'));
}

void addField(QVector<QPair<QString, QString>> &fields, const QString &name, const QString &value)
{
    fields.append(qMakePair(name, value));
}

QString bytesText(qsizetype count)
{
    return QStringLiteral("%1 字节").arg(count);
}

const QHash<int, QString> &roles()
{
    static const QHash<int, QString> table = {
        {0x00, QStringLiteral("Central")},
        {0x01, QStringLiteral("Peripheral")},
        {0x02, QStringLiteral("Observer")},
        {0x03, QStringLiteral("Broadcaster")},
    };
    return table;
}

// ---- commands ---------------------------------------------------------------------

DecodedPacket decodeCommand(QByteArrayView view)
{
    QVector<QPair<QString, QString>> fields;
    addField(fields, QStringLiteral("类型"), QStringLiteral("HCI Command"));
    const auto opcode = le16(view, 1);
    if (!opcode.has_value()) {
        addField(fields, QStringLiteral("原始长度"), bytesText(view.size()));
        DecodedPacket packet;
        packet.kind = PacketKind::Command;
        packet.summary = QStringLiteral("命令数据太短（不足 3 字节，读不到 opcode）");
        packet.fields = fields;
        return packet;
    }
    const int ogf = *opcode >> 10;
    const int ocf = *opcode & 0x3FF;
    const QString name = commandNames().value(*opcode);
    QByteArrayView params;
    std::optional<int> declared;
    QString summary;
    if (const auto paramLength = byteAt(view, 3)) {
        declared = paramLength;
        params = view.mid(kCommandHeaderBytes, *paramLength);
        summary = QStringLiteral("%1（opcode %2，参数 %3 字节）")
                      .arg(commandLabel(*opcode), hexNumber(*opcode, 4))
                      .arg(params.size());
        if (view.size() - kCommandHeaderBytes < *paramLength) {
            summary += QStringLiteral("：参数不完整（声明 %1 字节，实际 %2 字节）")
                           .arg(*paramLength)
                           .arg(view.size() - kCommandHeaderBytes);
        }
    } else {
        params = view.mid(view.size());
        summary = QStringLiteral("%1（opcode %2）：缺少参数长度字节")
                      .arg(commandLabel(*opcode), hexNumber(*opcode, 4));
    }

    addField(fields, QStringLiteral("opcode"), hexNumber(*opcode, 4));
    addField(fields, QStringLiteral("OGF"), hexNumber(ogf, 2));
    addField(fields, QStringLiteral("OCF"), hexNumber(ocf, 3));
    addField(fields, QStringLiteral("命令"), name.isEmpty() ? QStringLiteral("未知") : name);
    addField(fields, QStringLiteral("参数长度"),
             declared.has_value() ? QString::number(*declared) : QStringLiteral("（缺）"));
    addField(fields, QStringLiteral("参数"),
             params.isEmpty() ? QStringLiteral("（空）") : hexBytes(params));

    DecodedPacket packet;
    packet.kind = PacketKind::Command;
    packet.summary = summary;
    packet.fields = fields;
    packet.opcode = opcode;
    return packet;
}

// ---- events -----------------------------------------------------------------------

struct CommandCompleteFields {
    std::optional<int> opcode;
    std::optional<int> status;
    QString suffix;
};

CommandCompleteFields decodeCommandComplete(QByteArrayView params,
                                            QVector<QPair<QString, QString>> &fields)
{
    CommandCompleteFields result;
    const auto count = byteAt(params, 0);
    result.opcode = le16(params, 1);
    const QByteArrayView returned = params.mid(3);
    result.status = byteAt(returned, 0);
    if (count.has_value()) {
        addField(fields, QStringLiteral("剩余命令数"), QString::number(*count));
    }
    if (count.has_value() && *count == 0) {
        result.suffix = QStringLiteral("：没有待完成的命令");
        return result;
    }
    if (!result.opcode.has_value()) {
        result.suffix = QStringLiteral("：读不到完成的 opcode");
        return result;
    }
    addField(fields, QStringLiteral("完成的命令"), commandLabel(*result.opcode));
    addField(fields, QStringLiteral("opcode"), hexNumber(*result.opcode, 4));
    if (result.status.has_value()) {
        addField(fields, QStringLiteral("状态"), statusText(*result.status));
        result.suffix = QStringLiteral("：%1 · %2")
                            .arg(commandLabel(*result.opcode), statusText(*result.status));
        return result;
    }
    result.suffix = QStringLiteral("：%1（没有返回参数）").arg(commandLabel(*result.opcode));
    return result;
}

std::pair<std::optional<int>, std::optional<int>> decodeCommandStatus(
    QByteArrayView params, QVector<QPair<QString, QString>> &fields, QString &suffix)
{
    const auto status = byteAt(params, 0);
    const auto count = byteAt(params, 1);
    const auto opcode = le16(params, 2);
    suffix.clear();
    if (status.has_value()) {
        addField(fields, QStringLiteral("状态"), statusText(*status));
        suffix = QStringLiteral("：%1").arg(statusText(*status));
    }
    if (count.has_value()) {
        addField(fields, QStringLiteral("剩余命令数"), QString::number(*count));
    }
    if (opcode.has_value()) {
        addField(fields, QStringLiteral("命令"), commandLabel(*opcode));
        addField(fields, QStringLiteral("opcode"), hexNumber(*opcode, 4));
        suffix += QStringLiteral(" · %1").arg(commandLabel(*opcode));
    }
    return {status, opcode};
}

std::optional<int> decodeDisconnectComplete(QByteArrayView params,
                                            QVector<QPair<QString, QString>> &fields,
                                            QString &summary)
{
    const auto status = byteAt(params, 0);
    const auto rawHandle = le16(params, 1);
    const auto reason = byteAt(params, 3);
    if (rawHandle.has_value()) {
        const int handle = *rawHandle & 0x0FFF;
        addField(fields, QStringLiteral("连接句柄"), hexNumber(handle, 4));
        summary += QStringLiteral("：handle %1").arg(hexNumber(handle, 4));
    }
    if (status.has_value()) {
        addField(fields, QStringLiteral("状态"), statusText(*status));
    }
    if (reason.has_value()) {
        addField(fields, QStringLiteral("断开原因"), statusText(*reason));
        summary += QStringLiteral(" · %1").arg(statusText(*reason));
    }
    return status;
}

std::optional<int> decodeConnectionComplete(QByteArrayView params,
                                            QVector<QPair<QString, QString>> &fields,
                                            QString &address,
                                            QString &summary)
{
    const auto status = byteAt(params, 0);
    const auto rawHandle = le16(params, 1);
    if (params.size() >= 9) {
        address = addressText(params.mid(3, 6));
    }
    const auto linkType = byteAt(params, 9);
    const auto encryption = byteAt(params, 10);
    if (status.has_value()) {
        addField(fields, QStringLiteral("状态"), statusText(*status));
        summary += QStringLiteral("：%1").arg(statusText(*status));
    }
    if (rawHandle.has_value()) {
        const int handle = *rawHandle & 0x0FFF;
        addField(fields, QStringLiteral("连接句柄"), hexNumber(handle, 4));
        summary += QStringLiteral(" · handle %1").arg(hexNumber(handle, 4));
    }
    if (!address.isEmpty()) {
        addField(fields, QStringLiteral("对端地址"), address);
        summary += QStringLiteral(" · %1").arg(address);
    }
    if (linkType.has_value()) {
        addField(fields, QStringLiteral("链路类型"), hexNumber(*linkType, 1));
    }
    if (encryption.has_value()) {
        addField(fields, QStringLiteral("加密"),
                 *encryption != 0 ? QStringLiteral("已启用") : QStringLiteral("未启用"));
    }
    return status;
}

QString decodeCompletedPackets(QByteArrayView params,
                               QVector<QPair<QString, QString>> &fields,
                               QString summary)
{
    const auto count = byteAt(params, 0);
    if (!count.has_value()) {
        return summary + QStringLiteral("：参数太短");
    }
    addField(fields, QStringLiteral("连接数"), QString::number(*count));
    QStringList parts;
    for (int item = 0; item < std::min(*count, 8); ++item) {
        const auto handle = le16(params, 1 + item * 4);
        const auto packets = le16(params, 3 + item * 4);
        if (!handle.has_value() || !packets.has_value()) {
            break;
        }
        const int connectionHandle = *handle & 0x0FFF;
        parts.append(QStringLiteral("handle %1 × %2")
                         .arg(hexNumber(connectionHandle, 4))
                         .arg(*packets));
        addField(fields, QStringLiteral("连接 %1").arg(item + 1),
                 QStringLiteral("handle %1，%2 包")
                     .arg(hexNumber(connectionHandle, 4))
                     .arg(*packets));
    }
    if (!parts.isEmpty()) {
        summary += QStringLiteral("：") + parts.join(QStringLiteral("，"));
    }
    if (*count > 8) {
        summary += QStringLiteral("（只列出前 8 个，共 %1 个）").arg(*count);
    }
    return summary;
}

struct LeMetaResult {
    std::optional<int> subevent;
    std::optional<int> status;
    QString address;
    QString summary;
};

LeMetaResult decodeLeMeta(QByteArrayView params,
                          QVector<QPair<QString, QString>> &fields,
                          QString summary)
{
    LeMetaResult result;
    const auto subevent = byteAt(params, 0);
    if (!subevent.has_value()) {
        result.summary = summary + QStringLiteral("：缺少子事件码");
        return result;
    }
    result.subevent = subevent;
    const QString name = leSubeventNames().value(*subevent);
    addField(fields, QStringLiteral("LE 子事件"), hexNumber(*subevent, 2));
    addField(fields, QStringLiteral("LE 子事件名"), name.isEmpty() ? QStringLiteral("未知") : name);
    if (name.isEmpty()) {
        summary += QStringLiteral("：未知子事件 %1").arg(hexNumber(*subevent, 2));
    } else {
        summary += QStringLiteral("：%1（%2）").arg(name, hexNumber(*subevent, 2));
    }
    const QByteArrayView payload = params.mid(1);

    if (*subevent == 0x02) { // LE Advertising Report
        const auto reports = byteAt(payload, 0);
        if (reports.has_value()) {
            addField(fields, QStringLiteral("广播数"), QString::number(*reports));
        }
        if (payload.size() >= 9) {
            result.address = addressText(payload.mid(3, 6));
            addField(fields, QStringLiteral("广播地址"), result.address);
            addField(fields, QStringLiteral("地址类型"),
                     byteAt(payload, 2).value_or(0) != 0 ? QStringLiteral("随机")
                                                         : QStringLiteral("公共"));
        }
        if (reports.has_value()) {
            summary += QStringLiteral(" · 广播 %1 个").arg(*reports);
        }
        if (!result.address.isEmpty()) {
            summary += QStringLiteral(" · %1").arg(result.address);
        }
    } else if (*subevent == 0x01 || *subevent == 0x0A) { // LE Connection Complete / Enhanced
        result.status = byteAt(payload, 0);
        const auto rawHandle = le16(payload, 1);
        const auto role = byteAt(payload, 3);
        if (result.status.has_value()) {
            addField(fields, QStringLiteral("状态"), statusText(*result.status));
            summary += QStringLiteral(" · %1").arg(statusText(*result.status));
        }
        if (rawHandle.has_value()) {
            const int handle = *rawHandle & 0x0FFF;
            addField(fields, QStringLiteral("连接句柄"), hexNumber(handle, 4));
            summary += QStringLiteral(" · handle %1").arg(hexNumber(handle, 4));
        }
        if (role.has_value()) {
            addField(fields, QStringLiteral("角色"),
                     roles().value(*role, hexNumber(*role, 2)));
        }
        if (payload.size() >= 11) {
            result.address = addressText(payload.mid(5, 6));
            addField(fields, QStringLiteral("对端地址"), result.address);
            summary += QStringLiteral(" · %1").arg(result.address);
        }
    } else if (*subevent == 0x0D) { // LE Extended Advertising Report
        const auto reports = byteAt(payload, 0);
        if (reports.has_value()) {
            addField(fields, QStringLiteral("广播数"), QString::number(*reports));
            summary += QStringLiteral(" · 广播 %1 个").arg(*reports);
        }
    }
    result.summary = summary;
    return result;
}

DecodedPacket decodeEvent(QByteArrayView view)
{
    QVector<QPair<QString, QString>> fields;
    addField(fields, QStringLiteral("类型"), QStringLiteral("HCI Event"));
    const auto eventCode = byteAt(view, 1);
    if (!eventCode.has_value()) {
        addField(fields, QStringLiteral("原始长度"), bytesText(view.size()));
        DecodedPacket packet;
        packet.kind = PacketKind::Event;
        packet.summary = QStringLiteral("事件数据太短（不足 2 字节，读不到事件码）");
        packet.fields = fields;
        return packet;
    }
    const QString name = eventNames().value(*eventCode);
    QByteArrayView params;
    std::optional<int> declared;
    if (const auto paramLength = byteAt(view, 2)) {
        declared = paramLength;
        params = view.mid(3, *paramLength);
    } else {
        params = view.mid(3);
    }
    QString summary = name.isEmpty()
        ? QStringLiteral("未知事件 %1").arg(hexNumber(*eventCode, 2))
        : QStringLiteral("%1（事件 %2）").arg(name, hexNumber(*eventCode, 2));
    if (declared.has_value() && view.size() - 3 < *declared) {
        summary += QStringLiteral("：参数不完整（声明 %1 字节，实际 %2 字节）")
                       .arg(*declared)
                       .arg(view.size() - 3);
    }

    addField(fields, QStringLiteral("事件码"), hexNumber(*eventCode, 2));
    addField(fields, QStringLiteral("事件"), name.isEmpty() ? QStringLiteral("未知") : name);
    addField(fields, QStringLiteral("参数长度"),
             declared.has_value() ? QString::number(*declared) : QStringLiteral("（缺）"));
    addField(fields, QStringLiteral("参数"),
             params.isEmpty() ? QStringLiteral("（空）") : hexBytes(params));

    DecodedPacket packet;
    packet.kind = PacketKind::Event;
    packet.eventCode = eventCode;

    if (*eventCode == 0x0E) {
        const CommandCompleteFields complete = decodeCommandComplete(params, fields);
        packet.opcode = complete.opcode;
        packet.status = complete.status;
        summary += complete.suffix;
    } else if (*eventCode == 0x0F) {
        QString suffix;
        const auto statusAndOpcode = decodeCommandStatus(params, fields, suffix);
        packet.status = statusAndOpcode.first;
        packet.opcode = statusAndOpcode.second;
        summary += suffix;
    } else if (*eventCode == 0x05) {
        packet.status = decodeDisconnectComplete(params, fields, summary);
    } else if (*eventCode == 0x03) {
        packet.status = decodeConnectionComplete(params, fields, packet.address, summary);
    } else if (*eventCode == 0x13) {
        summary = decodeCompletedPackets(params, fields, summary);
    } else if (*eventCode == 0x3E) {
        const LeMetaResult meta = decodeLeMeta(params, fields, summary);
        packet.subevent = meta.subevent;
        packet.status = meta.status;
        packet.address = meta.address;
        summary = meta.summary;
    }

    packet.summary = summary;
    packet.fields = fields;
    return packet;
}

// ---- ACL / SCO / ISO ---------------------------------------------------------------

DecodedPacket decodeAcl(QByteArrayView view)
{
    QVector<QPair<QString, QString>> fields;
    addField(fields, QStringLiteral("类型"), QStringLiteral("HCI ACL"));
    const auto rawHandle = le16(view, 1);
    const auto dataLength = le16(view, 3);
    if (!rawHandle.has_value() || !dataLength.has_value()) {
        addField(fields, QStringLiteral("原始长度"), bytesText(view.size()));
        DecodedPacket packet;
        packet.kind = PacketKind::Acl;
        packet.summary = QStringLiteral("ACL 数据太短（不足 5 字节，读不到句柄或长度）");
        packet.fields = fields;
        return packet;
    }
    const int handle = *rawHandle & 0x0FFF;
    const int pb = (*rawHandle >> 12) & 0x3;
    const int bc = (*rawHandle >> 14) & 0x3;
    const QByteArrayView data = view.mid(kAclHeaderBytes, *dataLength);
    QString summary = QStringLiteral("handle %1 · PB %2 BC %3 · %4 字节")
                          .arg(hexNumber(handle, 4))
                          .arg(pb)
                          .arg(bc)
                          .arg(*dataLength);
    if (view.size() - kAclHeaderBytes < *dataLength) {
        summary += QStringLiteral("（数据不完整：声明 %1，实际 %2）")
                       .arg(*dataLength)
                       .arg(view.size() - kAclHeaderBytes);
    }

    addField(fields, QStringLiteral("连接句柄"), hexNumber(handle, 4));
    addField(fields, QStringLiteral("PB"), QString::number(pb));
    addField(fields, QStringLiteral("BC"), QString::number(bc));
    addField(fields, QStringLiteral("数据长度"), QString::number(*dataLength));
    if (data.size() >= 4) {
        const auto l2Length = le16(data, 0);
        const auto cid = le16(data, 2);
        if (l2Length.has_value() && cid.has_value()) {
            const QString cidName = l2capCidNames().value(*cid);
            const QByteArrayView l2Payload = data.mid(4, *l2Length);
            QString payloadHex = hexBytes(l2Payload.left(64));
            if (l2Payload.size() > 64) {
                payloadHex += QStringLiteral(" …");
            }
            addField(fields, QStringLiteral("L2CAP 长度"), QString::number(*l2Length));
            addField(fields, QStringLiteral("L2CAP CID"), hexNumber(*cid, 4));
            addField(fields, QStringLiteral("L2CAP 通道"),
                     cidName.isEmpty() ? QStringLiteral("未知") : cidName);
            addField(fields, QStringLiteral("L2CAP payload 长度"),
                     QString::number(l2Payload.size()));
            addField(fields, QStringLiteral("L2CAP payload"), payloadHex);
            summary += QStringLiteral(" · L2CAP CID %1").arg(hexNumber(*cid, 4));
            if (!cidName.isEmpty()) {
                summary += QStringLiteral("（%1）").arg(cidName);
            }
            summary += QStringLiteral(" 长度 %1").arg(*l2Length);
            if (*l2Length > data.size() - 4) {
                summary += QStringLiteral("（L2CAP 长度超出数据）");
            }
        }
    } else {
        summary += QStringLiteral(" · 不足 L2CAP 头（4 字节）");
    }

    DecodedPacket packet;
    packet.kind = PacketKind::Acl;
    packet.summary = summary;
    packet.fields = fields;
    return packet;
}

DecodedPacket decodeSco(QByteArrayView view)
{
    QVector<QPair<QString, QString>> fields;
    addField(fields, QStringLiteral("类型"), QStringLiteral("HCI SCO"));
    const auto rawHandle = le16(view, 1);
    const auto dataLength = byteAt(view, 3);
    if (!rawHandle.has_value() || !dataLength.has_value()) {
        addField(fields, QStringLiteral("原始长度"), bytesText(view.size()));
        DecodedPacket packet;
        packet.kind = PacketKind::Sco;
        packet.summary = QStringLiteral("SCO 数据太短（不足 4 字节，读不到句柄或长度）");
        packet.fields = fields;
        return packet;
    }
    const int handle = *rawHandle & 0x0FFF;
    addField(fields, QStringLiteral("连接句柄"), hexNumber(handle, 4));
    addField(fields, QStringLiteral("数据长度"), QString::number(*dataLength));
    QString summary = QStringLiteral("handle %1 · %2 字节")
                          .arg(hexNumber(handle, 4))
                          .arg(*dataLength);
    if (view.size() - kScoHeaderBytes < *dataLength) {
        summary += QStringLiteral("（数据不完整：声明 %1，实际 %2）")
                       .arg(*dataLength)
                       .arg(view.size() - kScoHeaderBytes);
    }
    DecodedPacket packet;
    packet.kind = PacketKind::Sco;
    packet.summary = summary;
    packet.fields = fields;
    return packet;
}

DecodedPacket decodeIso(QByteArrayView view)
{
    QVector<QPair<QString, QString>> fields;
    addField(fields, QStringLiteral("类型"), QStringLiteral("HCI ISO"));
    const auto rawHandle = le16(view, 1);
    const auto rawLength = le16(view, 3);
    if (!rawHandle.has_value() || !rawLength.has_value()) {
        addField(fields, QStringLiteral("原始长度"), bytesText(view.size()));
        DecodedPacket packet;
        packet.kind = PacketKind::Iso;
        packet.summary = QStringLiteral("ISO 数据太短（不足 4 字节，读不到句柄或长度）");
        packet.fields = fields;
        return packet;
    }
    const int handle = *rawHandle & 0x0FFF;
    const int pb = (*rawHandle >> 12) & 0x3;
    const int timestampFlag = (*rawHandle >> 14) & 0x1;
    const int dataLength = *rawLength & 0x3FFF;
    addField(fields, QStringLiteral("连接句柄"), hexNumber(handle, 4));
    addField(fields, QStringLiteral("PB"), QString::number(pb));
    addField(fields, QStringLiteral("时间戳标志"), QString::number(timestampFlag));
    addField(fields, QStringLiteral("数据长度"), QString::number(dataLength));
    QString summary = QStringLiteral("handle %1 · PB %2 TS %3 · %4 字节")
                          .arg(hexNumber(handle, 4))
                          .arg(pb)
                          .arg(timestampFlag)
                          .arg(dataLength);
    if (view.size() - kIsoHeaderBytes < dataLength) {
        summary += QStringLiteral("（数据不完整：声明 %1，实际 %2）")
                       .arg(dataLength)
                       .arg(view.size() - kIsoHeaderBytes);
    }
    DecodedPacket packet;
    packet.kind = PacketKind::Iso;
    packet.summary = summary;
    packet.fields = fields;
    return packet;
}

} // namespace

QString kindKey(PacketKind kind)
{
    switch (kind) {
    case PacketKind::Command:
        return QStringLiteral("command");
    case PacketKind::Event:
        return QStringLiteral("event");
    case PacketKind::Acl:
        return QStringLiteral("acl");
    case PacketKind::Sco:
        return QStringLiteral("sco");
    case PacketKind::Iso:
        return QStringLiteral("iso");
    case PacketKind::Unknown:
        break;
    }
    return QStringLiteral("unknown");
}

QString directionKey(Direction direction)
{
    return direction == Direction::Sent ? QStringLiteral("sent") : QStringLiteral("received");
}

PacketKind kindOf(std::optional<int> packetType)
{
    if (!packetType.has_value()) {
        return PacketKind::Unknown;
    }
    switch (*packetType) {
    case kH4Command:
        return PacketKind::Command;
    case kH4Acl:
        return PacketKind::Acl;
    case kH4Sco:
        return PacketKind::Sco;
    case kH4Event:
        return PacketKind::Event;
    case kH4Iso:
        return PacketKind::Iso;
    default:
        break;
    }
    return PacketKind::Unknown;
}

Direction directionOf(bool sent)
{
    return sent ? Direction::Sent : Direction::Received;
}

QString commandLabel(int opcode)
{
    const QString name = commandNames().value(opcode);
    if (!name.isEmpty()) {
        return name;
    }
    return QStringLiteral("OGF %1 OCF %2")
        .arg(hexNumber(opcode >> 10, 2), hexNumber(opcode & 0x3FF, 3));
}

QString statusText(int code)
{
    const QString name = statusNames().value(code);
    if (name.isEmpty()) {
        return QStringLiteral("未知状态 %1").arg(hexNumber(code, 2));
    }
    return QStringLiteral("%1（%2）").arg(name, hexNumber(code, 2));
}

const QHash<int, QString> &commandNames()
{
    static const QHash<int, QString> table = {
        {0x0401, QStringLiteral("Inquiry")},
        {0x0402, QStringLiteral("Inquiry Cancel")},
        {0x0405, QStringLiteral("Create Connection")},
        {0x0406, QStringLiteral("Disconnect")},
        {0x0407, QStringLiteral("Add SCO Connection")},
        {0x0409, QStringLiteral("Accept Connection Request")},
        {0x040A, QStringLiteral("Reject Connection Request")},
        {0x040B, QStringLiteral("Create Connection Cancel")},
        {0x0411, QStringLiteral("Authentication Requested")},
        {0x0413, QStringLiteral("Set Connection Encryption")},
        {0x0419, QStringLiteral("Remote Name Request")},
        {0x041A, QStringLiteral("Remote Name Request Cancel")},
        {0x041B, QStringLiteral("Read Remote Supported Features")},
        {0x041C, QStringLiteral("Read Remote Extended Features")},
        {0x041D, QStringLiteral("Read Remote Version Information")},
        {0x0C01, QStringLiteral("Set Event Mask")},
        {0x0C03, QStringLiteral("Reset")},
        {0x0C05, QStringLiteral("Set Event Filter")},
        {0x0C08, QStringLiteral("Flush")},
        {0x0C13, QStringLiteral("Write Local Name")},
        {0x0C14, QStringLiteral("Read Local Name")},
        {0x0C1A, QStringLiteral("Write Scan Enable")},
        {0x0C1B, QStringLiteral("Read Scan Enable")},
        {0x0C23, QStringLiteral("Read Class of Device")},
        {0x0C24, QStringLiteral("Write Class of Device")},
        {0x0C33, QStringLiteral("Read Buffer Size")},
        {0x0C52, QStringLiteral("Set Event Mask Page 2")},
        {0x0C56, QStringLiteral("Write LE Host Support")},
        {0x0C57, QStringLiteral("Read LE Host Support")},
        {0x1001, QStringLiteral("Read Local Version Information")},
        {0x1002, QStringLiteral("Read Local Supported Commands")},
        {0x1003, QStringLiteral("Read Local Supported Features")},
        {0x1005, QStringLiteral("Read Buffer Size")},
        {0x1009, QStringLiteral("Read BD_ADDR")},
        {0x2001, QStringLiteral("LE Set Event Mask")},
        {0x2002, QStringLiteral("LE Read Buffer Size")},
        {0x2003, QStringLiteral("LE Read Local Supported Features")},
        {0x2005, QStringLiteral("LE Set Random Address")},
        {0x2006, QStringLiteral("LE Set Advertising Parameters")},
        {0x2007, QStringLiteral("LE Read Advertising Channel TX Power")},
        {0x2008, QStringLiteral("LE Set Advertising Data")},
        {0x2009, QStringLiteral("LE Set Scan Response Data")},
        {0x200A, QStringLiteral("LE Set Advertising Enable")},
        {0x200B, QStringLiteral("LE Set Scan Parameters")},
        {0x200C, QStringLiteral("LE Set Scan Enable")},
        {0x200D, QStringLiteral("LE Create Connection")},
        {0x200E, QStringLiteral("LE Create Connection Cancel")},
        {0x200F, QStringLiteral("LE Read Filter Accept List Size")},
        {0x2010, QStringLiteral("LE Clear Filter Accept List")},
        {0x2011, QStringLiteral("LE Add Device To Filter Accept List")},
        {0x2012, QStringLiteral("LE Remove Device From Filter Accept List")},
        {0x2013, QStringLiteral("LE Clear Resolving List")},
        {0x2016, QStringLiteral("LE Read Remote Features")},
        {0x2027, QStringLiteral("LE Read Maximum Data Length")},
    };
    return table;
}

const QHash<int, QString> &eventNames()
{
    static const QHash<int, QString> table = {
        {0x01, QStringLiteral("Inquiry Complete")},
        {0x02, QStringLiteral("Inquiry Result")},
        {0x03, QStringLiteral("Connection Complete")},
        {0x04, QStringLiteral("Connection Request")},
        {0x05, QStringLiteral("Disconnect Complete")},
        {0x06, QStringLiteral("Authentication Complete")},
        {0x07, QStringLiteral("Remote Name Request Complete")},
        {0x08, QStringLiteral("Encryption Change")},
        {0x0B, QStringLiteral("Read Remote Supported Features Complete")},
        {0x0C, QStringLiteral("Read Remote Version Information Complete")},
        {0x0E, QStringLiteral("Command Complete")},
        {0x0F, QStringLiteral("Command Status")},
        {0x10, QStringLiteral("Hardware Error")},
        {0x12, QStringLiteral("Role Change")},
        {0x13, QStringLiteral("Number Of Completed Packets")},
        {0x1B, QStringLiteral("Max Slots Change")},
        {0x1C, QStringLiteral("Read Clock Offset Complete")},
        {0x1D, QStringLiteral("Connection Packet Type Changed")},
        {0x22, QStringLiteral("Inquiry Result with RSSI")},
        {0x23, QStringLiteral("Read Remote Extended Features Complete")},
        {0x2C, QStringLiteral("Synchronous Connection Complete")},
        {0x2D, QStringLiteral("Synchronous Connection Changed")},
        {0x2E, QStringLiteral("Sniff Subrating")},
        {0x2F, QStringLiteral("Extended Inquiry Result")},
        {0x30, QStringLiteral("Encryption Key Refresh Complete")},
        {0x31, QStringLiteral("IO Capability Request")},
        {0x32, QStringLiteral("IO Capability Response")},
        {0x33, QStringLiteral("User Confirmation Request")},
        {0x34, QStringLiteral("User Passkey Request")},
        {0x36, QStringLiteral("Simple Pairing Complete")},
        {0x38, QStringLiteral("Link Supervision Timeout Changed")},
        {0x3B, QStringLiteral("User Passkey Notification")},
        {0x3C, QStringLiteral("Keypress Notification")},
        {0x3D, QStringLiteral("Remote Host Supported Features Notification")},
        {0x3E, QStringLiteral("LE Meta")},
        {0x40, QStringLiteral("Physical Link Complete")},
        {0x45, QStringLiteral("Logical Link Complete")},
        {0x48, QStringLiteral("Number Of Completed Data Blocks")},
    };
    return table;
}

const QHash<int, QString> &leSubeventNames()
{
    static const QHash<int, QString> table = {
        {0x01, QStringLiteral("LE Connection Complete")},
        {0x02, QStringLiteral("LE Advertising Report")},
        {0x03, QStringLiteral("LE Connection Update Complete")},
        {0x04, QStringLiteral("LE Read Remote Features Complete")},
        {0x05, QStringLiteral("LE Long Term Key Request")},
        {0x06, QStringLiteral("LE Remote Connection Parameter Request")},
        {0x07, QStringLiteral("LE Data Length Change")},
        {0x08, QStringLiteral("LE Read Local P-256 Public Key Complete")},
        {0x09, QStringLiteral("LE Generate DHKey Complete")},
        {0x0A, QStringLiteral("LE Enhanced Connection Complete")},
        {0x0B, QStringLiteral("LE Directed Advertising Report")},
        {0x0C, QStringLiteral("LE PHY Update Complete")},
        {0x0D, QStringLiteral("LE Extended Advertising Report")},
        {0x0E, QStringLiteral("LE Periodic Advertising Sync Established")},
        {0x0F, QStringLiteral("LE Periodic Advertising Report")},
        {0x10, QStringLiteral("LE Periodic Advertising Sync Lost")},
        {0x11, QStringLiteral("LE Scan Timeout")},
        {0x12, QStringLiteral("LE Advertising Set Terminated")},
        {0x13, QStringLiteral("LE Scan Request Received")},
        {0x14, QStringLiteral("LE Channel Selection Algorithm")},
        {0x15, QStringLiteral("LE Connectionless IQ Report")},
        {0x16, QStringLiteral("LE Connection IQ Report")},
        {0x17, QStringLiteral("LE CTE Request Failed")},
        {0x18, QStringLiteral("LE Periodic Advertising Sync Transfer Received")},
        {0x19, QStringLiteral("LE CIS Established")},
        {0x1A, QStringLiteral("LE CIS Request")},
        {0x1B, QStringLiteral("LE Create CIS Complete")},
        {0x1C, QStringLiteral("LE Remove CIS Complete")},
    };
    return table;
}

const QHash<int, QString> &statusNames()
{
    static const QHash<int, QString> table = {
        {0x00, QStringLiteral("成功")},
        {0x01, QStringLiteral("Unknown HCI Command")},
        {0x02, QStringLiteral("Unknown Connection Identifier")},
        {0x03, QStringLiteral("Hardware Failure")},
        {0x04, QStringLiteral("Page Timeout")},
        {0x05, QStringLiteral("Authentication Failure")},
        {0x06, QStringLiteral("PIN or Key Missing")},
        {0x07, QStringLiteral("Memory Capacity Exceeded")},
        {0x08, QStringLiteral("Connection Timeout")},
        {0x09, QStringLiteral("Connection Limit Exceeded")},
        {0x0A, QStringLiteral("Synchronous Connection Limit To A Device Exceeded")},
        {0x0B, QStringLiteral("Connection Rejected due to Security Reasons")},
        {0x0C, QStringLiteral("Connection Rejected due to Unacceptable BD_ADDR")},
        {0x0D, QStringLiteral("Connection Terminated by Local Host")},
        {0x12, QStringLiteral("Connection Terminated by User")},
        {0x13, QStringLiteral("Connection Terminated due to Low Resources")},
        {0x14, QStringLiteral("Connection Terminated due to Power Off")},
        {0x22, QStringLiteral("LMP Response Timeout")},
        {0x23, QStringLiteral("LMP Error Transaction Collision")},
        {0x24, QStringLiteral("LMP PDU Not Allowed")},
        {0x28, QStringLiteral("Instant Passed")},
        {0x29, QStringLiteral("Pairing with Unit Key Not Supported")},
        {0x2A, QStringLiteral("Different Transaction Collision")},
        {0x3B, QStringLiteral("Unacceptable Connection Parameters")},
        {0x3D, QStringLiteral("Connection Terminated due to MIC Failure")},
        {0x3E, QStringLiteral("Connection Failed to be Established")},
        {0x42, QStringLiteral("Unknown Advertising Identifier")},
        {0x43, QStringLiteral("Limit Reached")},
        {0x44, QStringLiteral("Operation Cancelled by Host")},
        {0x45, QStringLiteral("Packet Too Long")},
    };
    return table;
}

const QHash<int, QString> &l2capCidNames()
{
    static const QHash<int, QString> table = {
        {0x0001, QStringLiteral("信令")},
        {0x0002, QStringLiteral("无连接")},
        {0x0003, QStringLiteral("AMP")},
        {0x0004, QStringLiteral("ATT")},
        {0x0005, QStringLiteral("LE 信令")},
        {0x0006, QStringLiteral("SMP")},
        {0x0007, QStringLiteral("BR/EDR SMP")},
    };
    return table;
}

DecodedPacket decodePacket(QByteArrayView view)
{
    if (view.isEmpty()) {
        DecodedPacket packet;
        packet.kind = PacketKind::Unknown;
        packet.summary = QStringLiteral("空记录（没有 H4 包类型字节）");
        return packet;
    }
    const int packetType = int(static_cast<uchar>(view.at(0)));
    switch (packetType) {
    case kH4Command:
        return decodeCommand(view);
    case kH4Acl:
        return decodeAcl(view);
    case kH4Sco:
        return decodeSco(view);
    case kH4Event:
        return decodeEvent(view);
    case kH4Iso:
        return decodeIso(view);
    default:
        break;
    }
    QVector<QPair<QString, QString>> fields;
    addField(fields, QStringLiteral("类型值"), hexNumber(packetType, 2));
    addField(fields, QStringLiteral("原始长度"), bytesText(view.size()));
    DecodedPacket packet;
    packet.kind = PacketKind::Unknown;
    packet.summary = QStringLiteral("未知 H4 包类型 %1（%2 字节）")
                         .arg(hexNumber(packetType, 2))
                         .arg(view.size());
    packet.fields = fields;
    return packet;
}

} // namespace egt::hci
