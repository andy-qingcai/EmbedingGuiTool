#pragma once

#include "tools/blebridge/domain/FrameCodec.h"

#include <QByteArray>
#include <QString>
#include <QVector>

#include <optional>

namespace egt::blebridge::proto {

/// Request commands (the authority is the blebridge host protocol contract;
/// values mirror host/src/blebridge/bridge.py CMD).
enum class Cmd : quint8 {
    Ping = 0x01,
    Info = 0x02,
    ScanStart = 0x03,
    ScanStop = 0x04,
    Connect = 0x05,
    Disconnect = 0x06,
    Mtu = 0x07,
    GattRead = 0x08,
    GattWrite = 0x09,
    Subscribe = 0x0A,
    Unsubscribe = 0x0B,
    DiscSvc = 0x0C,
    Reset = 0x0D,
};

/// Event commands (independent CMD space).
enum class Evt : quint8 {
    Scan = 0x20,
    Conn = 0x21,
    Disc = 0x22,
    Gattx = 0x23,
    Mtu = 0x24,
    Suota = 0x25,
    Debug = 0x8E,
};

/// GATTX sub-types (registered by the protocol contract section 7).
inline constexpr quint8 kGattxNotify = 0x00;
inline constexpr quint8 kGattxPeripheralWrite = 0x01;

/// Link roles carried by EVT.CONN / EVT.DISC.
inline constexpr quint8 kRoleCentral = 0;
inline constexpr quint8 kRolePeripheral = 1;

inline constexpr quint8 kStatusOk = 0x00;

/// Short protocol name of a command/response/event value (English token, for
/// counters and logs; the pane adds Chinese descriptions where it matters).
QString commandName(quint8 cmd);

// ---- request payload builders ------------------------------------------------

QByteArray pingPayload();
QByteArray scanStartPayload(quint16 durationMs);
QByteArray scanStopPayload();
/// mode 0 = public, 1 = random; `address` is 6 bytes in display order.
QByteArray connectPayload(quint8 addrType, const QByteArray &address);
QByteArray connectByNamePayload(const QString &name);
/// Empty payload: disconnect the peripheral link first, then central.
QByteArray disconnectPayload();
QByteArray disconnectPayload(quint8 addrType, const QByteArray &address);
QByteArray gattReadPayload(quint16 uuid16);
QByteArray gattWritePayload(quint16 uuid16, const QByteArray &value, bool withResponse);
QByteArray subscribePayload(quint16 uuid16);
QByteArray unsubscribePayload(quint16 uuid16);
/// `svcUuid16` 0 = re-discover the last successful service (empty payload).
QByteArray discSvcPayload(quint16 svcUuid16);
QByteArray resetPayload();

// ---- addresses and text fields ----------------------------------------------

/// Parse "AA:BB:CC:DD:EE:FF" (also '-'/space separated or bare hex) into the
/// 6 bytes in display order. Returns false for anything else.
QByteArray parseAddress(const QString &text, bool *ok);
QString formatAddress(const QByteArray &address);
/// "0x2A37"; uuid 0 stays "0x0000".
QString formatUuid16(quint16 value);
/// UUID input is hexadecimal, the "0x" prefix optional.
bool parseUuid16(const QString &text, quint16 *value);
/// Parse space/comma separated hex bytes ("01 02 AA").
bool parseHexBytes(const QString &text, QByteArray *out);
QString formatHexBytes(const QByteArray &data);

// ---- response ---------------------------------------------------------------

struct Response {
    bool valid = false;
    quint8 cmd = 0;
    quint8 seq = 0;
    quint8 status = 0;
    QByteArray body;
};

/// Split a response frame into status + body. Invalid when the command is not
/// a response or the frame carries no status byte.
Response parseResponse(const Frame &frame);

// ---- events -----------------------------------------------------------------

/// One EVT.SCAN record, with the advertisement TLV list decoded.
struct ScanReport {
    quint8 addrType = 0;       // 0 public, 1 random (Zephyr/HCI convention)
    QByteArray address;        // 6 bytes, display order
    int rssi = 0;              // signed dBm
    quint8 advType = 0;        // 0 connectable, 2 scannable, 3 non-connectable, 4 scan rsp
    QByteArray advertisement;  // raw AD TLV bytes
    QByteArray flags;          // AD 0x01
    QString name;              // AD 0x08 / 0x09
    QVector<quint16> serviceUuids; // AD 0x02 / 0x03
    bool hasManufacturerData = false; // AD 0xFF
    quint16 manufacturerId = 0;
    QByteArray manufacturerData;
    /// The TLV walk ran past the end of the advertisement bytes.
    bool truncated = false;
};

/// EVT.SCAN wire payload: [0x00][addr_type][6B addr][rssi i8][adv_type][AD...].
std::optional<ScanReport> parseScanEvent(const QByteArray &wire);
/// Walk AD TLVs into `report`. Stops at the first length byte 0 (padding) or
/// a TLV that does not fit; the latter sets `truncated`.
void parseAdvertisementData(const QByteArray &data, ScanReport *report);

struct ConnEvent {
    quint8 role = kRoleCentral;
    quint8 addrType = 0;
    QByteArray address; // 6 bytes, display order
};
/// EVT.CONN wire payload: [0x00][role][addr_type][6B addr].
std::optional<ConnEvent> parseConnEvent(const QByteArray &wire);

struct DiscEvent {
    quint8 role = kRoleCentral;
    quint8 reason = 0; // HCI error code
};
/// EVT.DISC wire payload: [0x00][role][reason].
std::optional<DiscEvent> parseDiscEvent(const QByteArray &wire);

struct GattxEvent {
    quint8 subtype = kGattxNotify;
    quint16 uuid16 = 0;
    /// Only set for the peripheral-write sub-type (0x01).
    quint16 handle = 0;
    QByteArray data;
};
/// EVT.GATTX wire payload: [0x00][uuid16 LE][data] or
/// [0x01][uuid16 LE][handle LE][data].
std::optional<GattxEvent> parseGattxEvent(const QByteArray &wire);

/// EVT.MTU wire payload: [0x00][mtu u16 LE].
std::optional<quint16> parseMtuEvent(const QByteArray &wire);

struct DebugEvent {
    QString tag;
    QString message;
};
/// EVT.DEBUG wire payload: [tag_len][tag][msg] (the tag length is the
/// "subtype" of this event, so this parser takes the full wire payload).
std::optional<DebugEvent> parseDebugEvent(const QByteArray &wire);

} // namespace egt::blebridge::proto
