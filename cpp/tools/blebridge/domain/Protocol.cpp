#include "tools/blebridge/domain/Protocol.h"

#include <QStringList>

namespace egt::blebridge::proto {
namespace {

bool isHexDigit(QChar character)
{
    const ushort code = character.unicode();
    return (code >= '0' && code <= '9') || (code >= 'a' && code <= 'f')
        || (code >= 'A' && code <= 'F');
}

int hexValue(QChar character)
{
    const ushort code = character.unicode();
    if (code >= '0' && code <= '9') {
        return code - '0';
    }
    if (code >= 'a' && code <= 'f') {
        return code - 'a' + 10;
    }
    return code - 'A' + 10;
}

quint16 readU16Le(const QByteArray &data, int offset)
{
    return static_cast<quint16>(static_cast<quint8>(data.at(offset))
                                | (static_cast<quint16>(static_cast<quint8>(data.at(offset + 1))) << 8));
}

void appendU16Le(QByteArray *out, quint16 value)
{
    out->append(static_cast<char>(value & 0xFF));
    out->append(static_cast<char>((value >> 8) & 0xFF));
}

QString hexValueText(quint8 value)
{
    return QStringLiteral("0x")
        + QString::number(value, 16).rightJustified(2, QLatin1Char('0')).toUpper();
}

} // namespace

QString commandName(quint8 cmd)
{
    switch (static_cast<Cmd>(cmd)) {
    case Cmd::Ping:
        return QStringLiteral("ping");
    case Cmd::Info:
        return QStringLiteral("info");
    case Cmd::ScanStart:
        return QStringLiteral("scan_start");
    case Cmd::ScanStop:
        return QStringLiteral("scan_stop");
    case Cmd::Connect:
        return QStringLiteral("connect");
    case Cmd::Disconnect:
        return QStringLiteral("disconnect");
    case Cmd::Mtu:
        return QStringLiteral("mtu");
    case Cmd::GattRead:
        return QStringLiteral("gatt_read");
    case Cmd::GattWrite:
        return QStringLiteral("gatt_write");
    case Cmd::Subscribe:
        return QStringLiteral("subscribe");
    case Cmd::Unsubscribe:
        return QStringLiteral("unsubscribe");
    case Cmd::DiscSvc:
        return QStringLiteral("disc_svc");
    case Cmd::Reset:
        return QStringLiteral("reset");
    }
    switch (static_cast<Evt>(cmd)) {
    case Evt::Scan:
        return QStringLiteral("EVT.SCAN");
    case Evt::Conn:
        return QStringLiteral("EVT.CONN");
    case Evt::Disc:
        return QStringLiteral("EVT.DISC");
    case Evt::Gattx:
        return QStringLiteral("EVT.GATTX");
    case Evt::Mtu:
        return QStringLiteral("EVT.MTU");
    case Evt::Suota:
        return QStringLiteral("EVT.SUOTA");
    case Evt::Debug:
        return QStringLiteral("EVT.DEBUG");
    }
    if (isResponseCommand(cmd)) {
        return commandName(static_cast<quint8>(cmd & 0x7F)) + QStringLiteral("_resp");
    }
    return hexValueText(cmd);
}

QByteArray pingPayload()
{
    return {};
}

QByteArray scanStartPayload(quint16 durationMs)
{
    QByteArray payload;
    appendU16Le(&payload, durationMs);
    return payload;
}

QByteArray scanStopPayload()
{
    return {};
}

QByteArray connectPayload(quint8 addrType, const QByteArray &address)
{
    if (address.size() != 6 || addrType > 1) {
        return {};
    }
    QByteArray payload;
    payload.append(static_cast<char>(addrType));
    payload.append(address);
    return payload;
}

QByteArray connectByNamePayload(const QString &name)
{
    const QByteArray utf8 = name.toUtf8();
    if (utf8.isEmpty() || utf8.size() > kMaxPayload - 1) {
        return {};
    }
    QByteArray payload;
    payload.append(static_cast<char>(0x02));
    payload.append(utf8);
    return payload;
}

QByteArray disconnectPayload()
{
    return {};
}

QByteArray disconnectPayload(quint8 addrType, const QByteArray &address)
{
    if (address.size() != 6 || addrType > 1) {
        return {};
    }
    QByteArray payload;
    payload.append(static_cast<char>(addrType));
    payload.append(address);
    return payload;
}

QByteArray gattReadPayload(quint16 uuid16)
{
    QByteArray payload;
    appendU16Le(&payload, uuid16);
    return payload;
}

QByteArray gattWritePayload(quint16 uuid16, const QByteArray &value, bool withResponse)
{
    QByteArray payload;
    payload.append(static_cast<char>(withResponse ? 0x00 : 0x01));
    appendU16Le(&payload, uuid16);
    payload.append(value);
    return payload;
}

QByteArray subscribePayload(quint16 uuid16)
{
    QByteArray payload;
    appendU16Le(&payload, uuid16);
    return payload;
}

QByteArray unsubscribePayload(quint16 uuid16)
{
    QByteArray payload;
    appendU16Le(&payload, uuid16);
    return payload;
}

QByteArray discSvcPayload(quint16 svcUuid16)
{
    if (svcUuid16 == 0) {
        return {};
    }
    QByteArray payload;
    appendU16Le(&payload, svcUuid16);
    return payload;
}

QByteArray resetPayload()
{
    return {};
}

QByteArray parseAddress(const QString &text, bool *ok)
{
    QString digits;
    digits.reserve(12);
    for (QChar character : text) {
        if (character == QLatin1Char(':') || character == QLatin1Char('-')
            || character == QLatin1Char(' ')) {
            continue;
        }
        if (!isHexDigit(character)) {
            if (ok != nullptr) {
                *ok = false;
            }
            return {};
        }
        digits.append(character.toUpper());
    }
    if (digits.size() != 12) {
        if (ok != nullptr) {
            *ok = false;
        }
        return {};
    }
    QByteArray address(6, '\0');
    for (int index = 0; index < 6; ++index) {
        address[index] = static_cast<char>((hexValue(digits.at(index * 2)) << 4)
                                           | hexValue(digits.at(index * 2 + 1)));
    }
    if (ok != nullptr) {
        *ok = true;
    }
    return address;
}

QString formatAddress(const QByteArray &address)
{
    if (address.size() != 6) {
        return {};
    }
    QStringList parts;
    parts.reserve(6);
    for (char raw : address) {
        parts.append(QString::number(static_cast<quint8>(raw), 16)
                         .rightJustified(2, QLatin1Char('0'))
                         .toUpper());
    }
    return parts.join(QLatin1Char(':'));
}

QString formatUuid16(quint16 value)
{
    return QStringLiteral("0x")
        + QString::number(value, 16).rightJustified(4, QLatin1Char('0')).toUpper();
}

bool parseUuid16(const QString &text, quint16 *value)
{
    QString digits = text.trimmed();
    if (digits.startsWith(QLatin1String("0x"), Qt::CaseInsensitive)) {
        digits = digits.mid(2);
    }
    if (digits.isEmpty() || digits.size() > 4) {
        return false;
    }
    quint16 parsed = 0;
    for (QChar character : digits) {
        if (!isHexDigit(character)) {
            return false;
        }
        parsed = static_cast<quint16>((parsed << 4) | static_cast<quint16>(hexValue(character)));
    }
    if (value != nullptr) {
        *value = parsed;
    }
    return true;
}

bool parseHexBytes(const QString &text, QByteArray *out)
{
    if (out == nullptr) {
        return false;
    }
    QString digits;
    digits.reserve(text.size());
    for (QChar character : text) {
        if (character.isSpace() || character == QLatin1Char(',')
            || character == QLatin1Char(':') || character == QLatin1Char('-')) {
            continue;
        }
        if (character == QLatin1Char('x') || character == QLatin1Char('X')) {
            return false;
        }
        if (!isHexDigit(character)) {
            return false;
        }
        digits.append(character);
    }
    if (digits.size() % 2 != 0) {
        return false;
    }
    QByteArray bytes(digits.size() / 2, '\0');
    for (int index = 0; index < bytes.size(); ++index) {
        bytes[index] = static_cast<char>((hexValue(digits.at(index * 2)) << 4)
                                         | hexValue(digits.at(index * 2 + 1)));
    }
    *out = bytes;
    return true;
}

QString formatHexBytes(const QByteArray &data)
{
    QStringList parts;
    parts.reserve(data.size());
    for (char raw : data) {
        parts.append(QString::number(static_cast<quint8>(raw), 16)
                         .rightJustified(2, QLatin1Char('0'))
                         .toUpper());
    }
    return parts.join(QLatin1Char(' '));
}

Response parseResponse(const Frame &frame)
{
    Response response;
    response.cmd = frame.cmd;
    response.seq = frame.seq;
    if (!isResponseCommand(frame.cmd) || frame.payload.isEmpty()) {
        return response;
    }
    response.valid = true;
    response.status = static_cast<quint8>(frame.payload.at(0));
    response.body = frame.payload.mid(1);
    return response;
}

void parseAdvertisementData(const QByteArray &data, ScanReport *report)
{
    if (report == nullptr) {
        return;
    }
    int offset = 0;
    while (offset < data.size()) {
        const int length = static_cast<quint8>(data.at(offset));
        if (length == 0) {
            break; // early termination or padding
        }
        if (offset + 1 + length > data.size()) {
            report->truncated = true;
            break;
        }
        const quint8 type = static_cast<quint8>(data.at(offset + 1));
        const QByteArray value = data.mid(offset + 2, length - 1);
        switch (type) {
        case 0x01: // flags
            report->flags = value;
            break;
        case 0x08: // shortened local name
        case 0x09: // complete local name
            if (!value.isEmpty()) {
                report->name = QString::fromUtf8(value);
            }
            break;
        case 0x02: // incomplete list of 16-bit service UUIDs
        case 0x03: // complete list of 16-bit service UUIDs
            for (int index = 0; index + 1 < value.size(); index += 2) {
                report->serviceUuids.append(readU16Le(value, index));
            }
            break;
        case 0xFF: // manufacturer specific data
            report->hasManufacturerData = true;
            if (value.size() >= 2) {
                report->manufacturerId = readU16Le(value, 0);
                report->manufacturerData = value.mid(2);
            } else {
                report->manufacturerData = value;
            }
            break;
        default:
            break;
        }
        offset += 1 + length;
    }
}

std::optional<ScanReport> parseScanEvent(const QByteArray &wire)
{
    if (wire.size() < 10 || static_cast<quint8>(wire.at(0)) != 0x00) {
        return std::nullopt;
    }
    ScanReport report;
    report.addrType = static_cast<quint8>(wire.at(1));
    report.address = wire.mid(2, 6);
    report.rssi = static_cast<qint8>(wire.at(8));
    report.advType = static_cast<quint8>(wire.at(9));
    report.advertisement = wire.mid(10);
    parseAdvertisementData(report.advertisement, &report);
    return report;
}

std::optional<ConnEvent> parseConnEvent(const QByteArray &wire)
{
    if (wire.size() < 9 || static_cast<quint8>(wire.at(0)) != 0x00) {
        return std::nullopt;
    }
    ConnEvent event;
    event.role = static_cast<quint8>(wire.at(1));
    event.addrType = static_cast<quint8>(wire.at(2));
    event.address = wire.mid(3, 6);
    return event;
}

std::optional<DiscEvent> parseDiscEvent(const QByteArray &wire)
{
    if (wire.size() < 3 || static_cast<quint8>(wire.at(0)) != 0x00) {
        return std::nullopt;
    }
    DiscEvent event;
    event.role = static_cast<quint8>(wire.at(1));
    event.reason = static_cast<quint8>(wire.at(2));
    return event;
}

std::optional<GattxEvent> parseGattxEvent(const QByteArray &wire)
{
    if (wire.isEmpty()) {
        return std::nullopt;
    }
    GattxEvent event;
    event.subtype = static_cast<quint8>(wire.at(0));
    if (event.subtype == kGattxNotify) {
        if (wire.size() < 3) {
            return std::nullopt;
        }
        event.uuid16 = readU16Le(wire, 1);
        event.data = wire.mid(3);
        return event;
    }
    if (event.subtype == kGattxPeripheralWrite) {
        if (wire.size() < 5) {
            return std::nullopt;
        }
        event.uuid16 = readU16Le(wire, 1);
        event.handle = readU16Le(wire, 3);
        event.data = wire.mid(5);
        return event;
    }
    return std::nullopt;
}

std::optional<quint16> parseMtuEvent(const QByteArray &wire)
{
    if (wire.size() < 3 || static_cast<quint8>(wire.at(0)) != 0x00) {
        return std::nullopt;
    }
    return readU16Le(wire, 1);
}

std::optional<DebugEvent> parseDebugEvent(const QByteArray &wire)
{
    if (wire.isEmpty()) {
        return std::nullopt;
    }
    const int tagLength = static_cast<quint8>(wire.at(0));
    if (1 + tagLength > wire.size()) {
        return std::nullopt;
    }
    DebugEvent event;
    event.tag = QString::fromUtf8(wire.mid(1, tagLength));
    event.message = QString::fromUtf8(wire.mid(1 + tagLength));
    return event;
}

} // namespace egt::blebridge::proto
