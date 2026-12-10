#pragma once

#include "domain/Layout.h"
#include "domain/MemoryPorts.h"

#include <QByteArray>
#include <QPair>

namespace egt::rtt {

/// Bytes read from an up channel and the ``RdOff`` that consumes them.
struct UpRead {
    QByteArray data;
    quint32 rdOff = 0;
    quint32 wrOff = 0;
    int size = 0;
};

/// Outcome of a down-buffer write: how much fit and the advanced ``WrOff``.
struct DownWrite {
    int requested = 0;
    int written = 0;
    quint32 wrOff = 0;
    quint32 rdOff = 0;
    int size = 0;

    bool truncated() const { return written < requested; }
};

/// One little-endian 32-bit field from target memory.
quint32 readU32(const MemoryReader &reader, quint64 address);

/// One little-endian 32-bit field into target memory.
void writeU32(MemoryWriter &writer, quint64 address, quint32 value);

/// Bytes currently in the ring; ``0`` when both offsets are equal (empty).
int usedBytes(int size, quint32 wrOff, quint32 rdOff);

/// Bytes a write can still take; one byte is reserved to tell full from empty.
int freeBytes(int size, quint32 wrOff, quint32 rdOff);

/// ``(WrOff, RdOff)`` as they are in target memory now, wrapped into the buffer.
QPair<quint32, quint32> readOffsets(const RttChannel &channel, const MemoryReader &reader);

void writeRdOff(const RttChannel &channel, MemoryWriter &writer, quint32 rdOff);
void writeWrOff(const RttChannel &channel, MemoryWriter &writer, quint32 wrOff);

/// Read what an up channel holds now (at most ``maxBytes``; -1 = all),
/// without consuming it. The returned ``rdOff`` is the value to write back
/// once the bytes are accepted.
UpRead readUpBuffer(const RttChannel &channel,
                    const MemoryReader &reader,
                    int maxBytes = -1);

/// Write as much of ``data`` as fits into a down channel and advance ``WrOff``.
DownWrite writeDownBuffer(const RttChannel &channel,
                          const MemoryReader &reader,
                          MemoryWriter &writer,
                          const QByteArray &data);

} // namespace egt::rtt
