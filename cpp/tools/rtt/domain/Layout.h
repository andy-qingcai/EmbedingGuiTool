#pragma once

#include "domain/MemoryPorts.h"

#include <QByteArray>
#include <QString>
#include <QVector>

#include <optional>

namespace egt::rtt {

/// The signature in ``acID``; the remaining six bytes are NUL.
QByteArray rttId();

/// ``acID[16]``: the signature plus NUL padding.
QByteArray rttIdField();

/// ``acID[16]`` + two int32 counters.
inline constexpr int ControlBlockHeaderSize = 24;

/// SEGGER_RTT_MAX_NUM_UP_BUFFERS / _DOWN_BUFFERS are small (2 or 3); a block
/// claiming hundreds is not a block, it is a false positive in scanned memory.
inline constexpr int MaxChannels = 32;

/// A channel buffer bigger than this is not an RTT buffer.
inline constexpr int MaxBufferSize = 64 << 20;

/// A name is a NUL-terminated string; stop well before any sane name ends.
inline constexpr int NameLimit = 64;

/// Pointers on the targets this tool serves stay well below 2^48; a larger
/// "pointer" is two 32-bit fields read as one 64-bit pointer.
inline constexpr quint64 MaxAddress = 1ULL << 48;

inline constexpr char DirectionUp[] = "up";
inline constexpr char DirectionDown[] = "down";

/// Where the five/six descriptor fields sit.
enum class BufferLayout {
    Simple, ///< name, Size, Flags, WrOff, RdOff; rings follow the table
    Segger, ///< name, pBuffer, Size, WrOff, RdOff, Flags
};

QString bufferLayoutName(BufferLayout layout);

/// Pointer width and descriptor flavour; both can be detected from memory.
struct RttLayout {
    int pointerSize = 4;
    BufferLayout bufferLayout = BufferLayout::Simple;

    /// Bytes one descriptor takes (pointer fields first, then 32-bit fields).
    int descriptorSize() const;

    /// Bytes from the signature through the last descriptor.
    int controlBlockSize(int maxUp, int maxDown) const;
};

/// One up or down channel, with absolute addresses for every live field.
struct RttChannel {
    int index = 0;
    QString direction;
    QString name;
    quint64 nameAddress = 0;
    quint64 dataAddress = 0;
    int size = 0;
    quint32 flags = 0;
    quint64 wrOffAddress = 0;
    quint64 rdOffAddress = 0;
};

/// A parsed control block: where it is, which layout, and its channels.
struct RttControlBlock {
    quint64 address = 0;
    int pointerSize = 4;
    BufferLayout bufferLayout = BufferLayout::Simple;
    int maxUp = 0;
    int maxDown = 0;
    QVector<RttChannel> up;
    QVector<RttChannel> down;

    RttLayout layout() const;
    const RttChannel *upChannel(int index) const;
    const RttChannel *downChannel(int index) const;
};

/// Offset of the first exact ``SEGGER RTT`` signature, or nothing.
std::optional<int> findControlBlock(const QByteArray &memory);

/// Parse a control block whose signature is at ``blob[0]``. Every returned
/// address is absolute (``baseAddress`` is the target address of ``blob[0]``).
RttControlBlock parseControlBlock(const QByteArray &blob,
                                  quint64 baseAddress = 0,
                                  int pointerSize = 4,
                                  BufferLayout bufferLayout = BufferLayout::Simple);

/// Parse a signature-bearing block, trying the layouts when they are not given.
/// The first combination that validates wins; simple is tried first.
RttControlBlock detectControlBlock(const QByteArray &blob,
                                   quint64 baseAddress = 0,
                                   std::optional<int> pointerSize = std::nullopt,
                                   std::optional<BufferLayout> bufferLayout = std::nullopt);

/// The channel's name from target memory (``""`` when it has none).
QString readChannelName(const MemoryReader &reader, const RttChannel &channel, int limit = NameLimit);

/// The block with every channel's name read from the target.
RttControlBlock resolveChannelNames(const RttControlBlock &block,
                                    const MemoryReader &reader,
                                    int limit = NameLimit);

} // namespace egt::rtt
