#pragma once

#include <QByteArray>
#include <QString>
#include <QtGlobal>

#include <optional>
#include <stdexcept>

namespace egt::qlog {

// QuickLog wire format (docs/design/02-wire-format.md of the reference
// project). All multi-byte integers are little-endian:
//
//   offset  size  field
//   0       2     SYNC 0xA5 0x55
//   2       1     HDR  bits 7..6 = severity, bits 5..0 = payload length
//                     (0x3F means: one EXTLEN byte follows)
//   3(+1)   4     String ID (quint32 LE)
//   7(+1)   N     ARGS
//   ...     T     optional timestamp (1/2/4/8 bytes, QLOG_CFG_TIMESTAMP)
//   ...     2     CRC16-CCITT-FALSE over HDR..last payload byte

inline constexpr quint8 kSync0 = 0xA5;
inline constexpr quint8 kSync1 = 0x55;
inline constexpr int kSyncSize = 2;
inline constexpr int kHdrSize = 1;
inline constexpr int kIdSize = 4;
inline constexpr int kCrcSize = 2;
inline constexpr int kSevShift = 6;
inline constexpr int kLen0Mask = 0x3F;
inline constexpr int kLen0Ext = 0x3F;
inline constexpr int kPayloadMax = 255;
/// CRC16-CCITT-FALSE check value: CRC("123456789") = 0x29B1.
inline constexpr quint16 kCrcCheckValue = 0x29B1;
/// Largest possible frame: SYNC + HDR + EXTLEN + payload + CRC.
inline constexpr int kMaxFrameBytes = kSyncSize + kHdrSize + 1 + kPayloadMax + kCrcSize;

enum class Severity { Error = 0, Warn = 1, Info = 2, Debug = 3 };
inline constexpr int kSeverityCount = 4;

QString severityName(Severity severity);
std::optional<Severity> severityFromInt(int value);

/// Field kinds the host derives from a printf conversion (format spec §4.2).
enum class FieldType { I32, U32, I64, U64, F64, Str, Char, Ptr };

QString fieldTypeName(FieldType type);

/// Host-side configuration that must match the firmware build
/// (QLOG_CFG_TIMESTAMP / QLOG_CFG_TS_BYTES / QLOG_CFG_LONG_BYTES /
/// QLOG_CFG_PTR_BYTES).
struct ProtocolConfig {
    bool timestamp = false;
    int tsBytes = 4;
    int longBytes = 4;
    int ptrBytes = 4;
};

bool operator==(const ProtocolConfig &left, const ProtocolConfig &right);
inline bool operator!=(const ProtocolConfig &left, const ProtocolConfig &right)
{
    return !(left == right);
}

/// Empty string when the configuration is valid; otherwise a sentence that
/// names the offending member.
QString configError(const ProtocolConfig &config);

class ProtocolError : public std::runtime_error {
public:
    explicit ProtocolError(const QString &message);
    QString message() const { return QString::fromUtf8(what()); }
};

/// CRC16-CCITT-FALSE: poly 0x1021, init 0xFFFF, no reflection, no final xor.
quint16 crc16(const QByteArray &data, quint16 crc = 0xFFFF);

/// HDR byte plus the EXTLEN byte when `payloadLength` needs it.
QByteArray encodeHdr(Severity severity, int payloadLength);

/// Assemble a complete frame. Throws ProtocolError for an invalid config, a
/// severity outside 0..3 or a payload larger than 255 bytes.
QByteArray encodeFrame(Severity severity, quint32 stringId, const QByteArray &args,
                       std::optional<quint64> timestamp, const ProtocolConfig &config);

} // namespace egt::qlog
