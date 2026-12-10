#include "domain/Ring.h"

#include "domain/RttError.h"

#include <algorithm>
#include <stdexcept>

namespace egt::rtt {

namespace {

quint32 normalise(int size, quint32 offset)
{
    if (size <= 0) {
        throw RttError(RttErrorKind::Buffer,
                       QStringLiteral("缓冲大小必须为正，收到 %1").arg(size));
    }
    return offset % static_cast<quint32>(size);
}

QByteArray littleEndian(quint32 value)
{
    QByteArray bytes(4, '\0');
    bytes[0] = static_cast<char>(value & 0xFF);
    bytes[1] = static_cast<char>((value >> 8) & 0xFF);
    bytes[2] = static_cast<char>((value >> 16) & 0xFF);
    bytes[3] = static_cast<char>((value >> 24) & 0xFF);
    return bytes;
}

} // namespace

quint32 readU32(const MemoryReader &reader, quint64 address)
{
    const QByteArray raw = reader.readMemory(address, 4);
    if (raw.size() != 4) {
        throw RttError(RttErrorKind::Memory,
                       QStringLiteral("读取 0x%1 处的 32 位字段失败：只收到 %2 字节")
                           .arg(QString::number(address, 16))
                           .arg(raw.size()));
    }
    const auto *bytes = reinterpret_cast<const unsigned char *>(raw.constData());
    return static_cast<quint32>(bytes[0]) | (static_cast<quint32>(bytes[1]) << 8)
        | (static_cast<quint32>(bytes[2]) << 16) | (static_cast<quint32>(bytes[3]) << 24);
}

void writeU32(MemoryWriter &writer, quint64 address, quint32 value)
{
    writer.writeMemory(address, littleEndian(value));
}

int usedBytes(int size, quint32 wrOff, quint32 rdOff)
{
    if (size <= 0) {
        throw RttError(RttErrorKind::Buffer,
                       QStringLiteral("缓冲大小必须为正，收到 %1").arg(size));
    }
    return static_cast<int>((wrOff - rdOff) % static_cast<quint32>(size));
}

int freeBytes(int size, quint32 wrOff, quint32 rdOff)
{
    const int used = usedBytes(size, wrOff, rdOff);
    return std::max(size - 1 - used, 0);
}

QPair<quint32, quint32> readOffsets(const RttChannel &channel, const MemoryReader &reader)
{
    const quint32 wr = normalise(channel.size, readU32(reader, channel.wrOffAddress));
    const quint32 rd = normalise(channel.size, readU32(reader, channel.rdOffAddress));
    return {wr, rd};
}

void writeRdOff(const RttChannel &channel, MemoryWriter &writer, quint32 rdOff)
{
    writeU32(writer, channel.rdOffAddress, normalise(channel.size, rdOff));
}

void writeWrOff(const RttChannel &channel, MemoryWriter &writer, quint32 wrOff)
{
    writeU32(writer, channel.wrOffAddress, normalise(channel.size, wrOff));
}

UpRead readUpBuffer(const RttChannel &channel, const MemoryReader &reader, int maxBytes)
{
    if (channel.direction != QLatin1String(DirectionUp)) {
        throw RttError(RttErrorKind::Buffer,
                       QStringLiteral("通道 %1 不是 up 通道").arg(channel.index));
    }
    if (maxBytes < -1) {
        throw std::invalid_argument("maxBytes must be >= 0 (-1 means unlimited)");
    }
    const auto [wr, rd] = readOffsets(channel, reader);
    int available = usedBytes(channel.size, wr, rd);
    if (maxBytes >= 0) {
        available = std::min(available, maxBytes);
    }
    if (available == 0) {
        return UpRead{QByteArray(), rd, wr, channel.size};
    }

    const int first = std::min(available, channel.size - static_cast<int>(rd));
    QByteArray data = reader.readMemory(channel.dataAddress + rd, first);
    if (data.size() < first) {
        return UpRead{data, static_cast<quint32>((rd + static_cast<quint32>(data.size()))
                                                 % static_cast<quint32>(channel.size)),
                      wr, channel.size};
    }
    const int remaining = available - first;
    if (remaining > 0) {
        data.append(reader.readMemory(channel.dataAddress, remaining));
    }
    return UpRead{data,
                  static_cast<quint32>((rd + static_cast<quint32>(data.size()))
                                       % static_cast<quint32>(channel.size)),
                  wr, channel.size};
}

DownWrite writeDownBuffer(const RttChannel &channel,
                          const MemoryReader &reader,
                          MemoryWriter &writer,
                          const QByteArray &data)
{
    if (channel.direction != QLatin1String(DirectionDown)) {
        throw RttError(RttErrorKind::Buffer,
                       QStringLiteral("通道 %1 不是 down 通道").arg(channel.index));
    }
    if (data.isEmpty()) {
        throw std::invalid_argument("data must not be empty");
    }
    const auto [wr, rd] = readOffsets(channel, reader);
    const int free = freeBytes(channel.size, wr, rd);
    const int take = std::min(static_cast<int>(data.size()), free);
    if (take == 0) {
        return DownWrite{static_cast<int>(data.size()), 0, wr, rd, channel.size};
    }

    const int first = std::min(take, channel.size - static_cast<int>(wr));
    writer.writeMemory(channel.dataAddress + wr, data.left(first));
    if (take > first) {
        writer.writeMemory(channel.dataAddress, data.mid(first, take - first));
    }
    const quint32 newWr = static_cast<quint32>((wr + static_cast<quint32>(take))
                                               % static_cast<quint32>(channel.size));
    writeWrOff(channel, writer, newWr);
    return DownWrite{static_cast<int>(data.size()), take, newWr, rd, channel.size};
}

} // namespace egt::rtt
