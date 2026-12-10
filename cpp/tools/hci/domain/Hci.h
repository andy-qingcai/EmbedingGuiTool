#pragma once

#include <QByteArrayView>
#include <QHash>
#include <QPair>
#include <QString>
#include <QVector>

#include <optional>

namespace egt::hci {

inline constexpr int kH4Command = 0x01;
inline constexpr int kH4Acl = 0x02;
inline constexpr int kH4Sco = 0x03;
inline constexpr int kH4Event = 0x04;
inline constexpr int kH4Iso = 0x05;

enum class PacketKind { Command, Event, Acl, Sco, Iso, Unknown };
enum class Direction { Sent, Received };

QString kindKey(PacketKind kind);
QString directionKey(Direction direction);
PacketKind kindOf(std::optional<int> packetType);
Direction directionOf(bool sent);

/// One decoded HCI packet: a sentence, its fields, and what filtering needs.
struct DecodedPacket {
    PacketKind kind = PacketKind::Unknown;
    QString summary;
    QVector<QPair<QString, QString>> fields;
    std::optional<int> opcode;
    std::optional<int> eventCode;
    /// LE Meta sub-event code, when there is one.
    std::optional<int> subevent;
    std::optional<int> status;
    /// Peer address (AA:BB:CC:DD:EE:FF), when the packet carries one.
    QString address;
};

/// Describe one H4 packet (the first byte is the packet type). Never fails for
/// a malformed packet: a short or unknown one becomes a sentence and, where
/// possible, the bytes it did have.
DecodedPacket decodePacket(QByteArrayView payload);

QString commandLabel(int opcode);
QString statusText(int code);

const QHash<int, QString> &commandNames();
const QHash<int, QString> &eventNames();
const QHash<int, QString> &leSubeventNames();
const QHash<int, QString> &statusNames();
const QHash<int, QString> &l2capCidNames();

} // namespace egt::hci
