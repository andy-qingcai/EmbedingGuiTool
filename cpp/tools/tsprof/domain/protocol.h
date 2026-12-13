#pragma once

#include <QByteArray>
#include <QString>

#include <cstdint>

namespace egt::tsprof {

/// TSTRP v2 wire constants, one-to-one with docs/protocol.md of the firmware
/// timestamp module. The PC decoder and the MCU middleware share this contract;
/// neither side may extend it without a version bump.
///
/// Session header (all multi-byte integers little-endian):
///     magic "TSTR" (4) | version (1) | tick_hz (u32) | flags (1)
///     | chan_count (1) | start_tick (u32) | channel descriptors
/// A channel descriptor is `id (1) | kind (1) | name_len (1) | name (UTF-8)`.
///
/// Every record is a fixed 5-byte frame `[type:3 | channel:5][payload:u32 LE]`.
inline constexpr int kHeaderMinBytes = 15;
inline constexpr int kFrameBytes = 5;
inline constexpr quint8 kVersion = 2;
inline constexpr int kMaxChannels = 32;
inline constexpr int kResyncMinRun = 8;

/// Adjacent tick-carrying records must be closer than 2^31 ticks for the
/// unsigned modular delta to be unambiguous (the heartbeat guarantees it).
inline constexpr quint32 kMaxPlausibleDelta = 0x80000000u;

/// flags bit 0: the tick source is a CPU cycle counter (e.g. DWT CYCCNT).
inline constexpr quint8 kFlagCycleCounter = 0x01;

/// Channel kind bits: bit 0 allows INSTANT records, bit 1 allows BEGIN/END.
inline constexpr quint8 kKindInstant = 0x01;
inline constexpr quint8 kKindSpan = 0x02;

/// Record types. 6..7 are reserved and must be treated as corruption.
enum class RecordType : quint8 {
    Instant = 0,
    Begin = 1,
    End = 2,
    Drop = 3,
    DropCount = 4,
    Seq = 5,
};

/// True for types whose payload is an absolute tick value (0..3).
bool isTickType(RecordType type);

/// The English protocol name, e.g. "INSTANT"; used by exports and logs.
QString recordTypeName(RecordType type);

/// The user-visible Chinese name, e.g. "即时".
QString recordTypeLabel(RecordType type);

/// Chinese description of the channel kind bitmask ("即时", "区间", ...).
QString channelKindLabel(quint8 kind);

/// Little-endian u32 reader at `pos`; the caller guarantees 4 bytes.
quint32 readU32Le(const QByteArray &data, qsizetype pos);

/// Build one 5-byte frame. Used by synthetic fixtures and future encoders.
QByteArray encodeFrame(RecordType type, quint8 channel, quint32 payload);

} // namespace egt::tsprof
