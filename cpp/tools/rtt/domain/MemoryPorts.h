#pragma once

#include <QByteArray>

namespace egt::rtt {

/// The read side of target memory the RTT domain works through. Nothing here
/// knows GDB: the adapter that reaches the target (a GDB RSP session, a fake
/// in a test) supplies these. Addresses are absolute target addresses.
class MemoryReader {
public:
    virtual ~MemoryReader() = default;

    /// Read target memory; returns fewer bytes only when the range is cut short.
    virtual QByteArray readMemory(quint64 address, int length) const = 0;
};

/// The write side of target memory.
class MemoryWriter {
public:
    virtual ~MemoryWriter() = default;

    /// Write target memory; throws when the target refuses the range.
    virtual void writeMemory(quint64 address, const QByteArray &data) = 0;
};

} // namespace egt::rtt
