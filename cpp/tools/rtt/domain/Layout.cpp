#include "domain/Layout.h"

#include "domain/RttError.h"

#include <QStringList>

#include <stdexcept>

namespace egt::rtt {

namespace {

struct FieldOffsets {
    int name = 0;
    int data = -1; // -1: the simple layout has no data pointer
    int size = 0;
    int flags = 0;
    int wr = 0;
    int rd = 0;
};

FieldOffsets layoutFields(const RttLayout &layout)
{
    const int pointer = layout.pointerSize;
    if (layout.bufferLayout == BufferLayout::Simple) {
        return FieldOffsets{0, -1, pointer, pointer + 4, pointer + 8, pointer + 12};
    }
    return FieldOffsets{0, pointer, 2 * pointer, 2 * pointer + 12, 2 * pointer + 4,
                        2 * pointer + 8};
}

quint32 readU32(const QByteArray &blob, int offset, const QString &what)
{
    if (offset < 0 || offset + 4 > blob.size()) {
        throw RttError(RttErrorKind::Layout,
                       QStringLiteral("%1 处读不到 32 位字段（偏移 %2）").arg(what).arg(offset));
    }
    const auto *bytes = reinterpret_cast<const unsigned char *>(blob.constData() + offset);
    return static_cast<quint32>(bytes[0]) | (static_cast<quint32>(bytes[1]) << 8)
        | (static_cast<quint32>(bytes[2]) << 16) | (static_cast<quint32>(bytes[3]) << 24);
}

quint64 readPointer(const QByteArray &blob, int offset, int pointerSize, const QString &what)
{
    if (offset < 0 || offset + pointerSize > blob.size()) {
        throw RttError(RttErrorKind::Layout,
                       QStringLiteral("%1 处读不到 %2 字节指针").arg(what).arg(pointerSize));
    }
    quint64 value = 0;
    const auto *bytes = reinterpret_cast<const unsigned char *>(blob.constData() + offset);
    for (int i = 0; i < pointerSize; ++i) {
        value |= static_cast<quint64>(bytes[i]) << (8 * i);
    }
    return value;
}

int checkedOffset(const QString &name, quint32 value, int size)
{
    if (value > static_cast<quint32>(size)) {
        throw RttError(RttErrorKind::Layout,
                       QStringLiteral("%1 %2 超出 %3 字节的缓冲区")
                           .arg(name, QStringLiteral("0x") + QString::number(value, 16),
                                QStringLiteral("0x") + QString::number(size, 16)));
    }
    return static_cast<int>(value);
}

QString readName(const MemoryReader &reader, quint64 address, int limit)
{
    if (address == 0) {
        return QString();
    }
    QByteArray raw = reader.readMemory(address, limit);
    const int end = raw.indexOf('\0');
    if (end >= 0) {
        raw.truncate(end);
    }
    return QString::fromUtf8(raw);
}

} // namespace

QByteArray rttId()
{
    return QByteArray("SEGGER RTT");
}

QByteArray rttIdField()
{
    QByteArray field = rttId();
    field.append(QByteArray(16 - field.size(), '\0'));
    return field;
}

QString bufferLayoutName(BufferLayout layout)
{
    return layout == BufferLayout::Simple ? QStringLiteral("simple") : QStringLiteral("segger");
}

int RttLayout::descriptorSize() const
{
    if (bufferLayout == BufferLayout::Simple) {
        return pointerSize + 4 * 4;
    }
    return 2 * pointerSize + 4 * 4;
}

int RttLayout::controlBlockSize(int maxUp, int maxDown) const
{
    return ControlBlockHeaderSize + (maxUp + maxDown) * descriptorSize();
}

RttLayout RttControlBlock::layout() const
{
    return RttLayout{pointerSize, bufferLayout};
}

const RttChannel *RttControlBlock::upChannel(int index) const
{
    for (const RttChannel &channel : up) {
        if (channel.index == index) {
            return &channel;
        }
    }
    return nullptr;
}

const RttChannel *RttControlBlock::downChannel(int index) const
{
    for (const RttChannel &channel : down) {
        if (channel.index == index) {
            return &channel;
        }
    }
    return nullptr;
}

std::optional<int> findControlBlock(const QByteArray &memory)
{
    const int offset = memory.indexOf(rttIdField());
    if (offset < 0) {
        return std::nullopt;
    }
    return offset;
}

RttControlBlock parseControlBlock(const QByteArray &blob,
                                  quint64 baseAddress,
                                  int pointerSize,
                                  BufferLayout bufferLayout)
{
    if (pointerSize != 4 && pointerSize != 8) {
        throw std::invalid_argument("pointerSize must be 4 or 8");
    }
    const RttLayout layout{pointerSize, bufferLayout};
    if (blob.size() < ControlBlockHeaderSize) {
        throw RttError(RttErrorKind::Layout,
                       QStringLiteral("控制块头部被截断：需要 %1 字节，只有 %2 字节")
                           .arg(ControlBlockHeaderSize)
                           .arg(blob.size()));
    }
    if (blob.left(16) != rttIdField()) {
        throw RttError(RttErrorKind::Layout, QStringLiteral("这里没有 SEGGER RTT 控制块签名"));
    }
    const quint32 maxUp = readU32(blob, 16, QStringLiteral("MaxNumUpBuffers"));
    const quint32 maxDown = readU32(blob, 20, QStringLiteral("MaxNumDownBuffers"));
    if (maxUp > static_cast<quint32>(MaxChannels) || maxDown > static_cast<quint32>(MaxChannels)) {
        throw RttError(RttErrorKind::Layout,
                       QStringLiteral("通道数量不合理：up=%1 down=%2（上限 %3）")
                           .arg(maxUp)
                           .arg(maxDown)
                           .arg(MaxChannels));
    }
    const int needed = layout.controlBlockSize(static_cast<int>(maxUp), static_cast<int>(maxDown));
    if (blob.size() < needed) {
        throw RttError(RttErrorKind::Layout,
                       QStringLiteral("控制块不完整：需要 %1 字节，只有 %2 字节（up=%3 down=%4，"
                                      "描述符 %5 字节）")
                           .arg(needed)
                           .arg(blob.size())
                           .arg(maxUp)
                           .arg(maxDown)
                           .arg(layout.descriptorSize()));
    }

    const FieldOffsets fields = layoutFields(layout);
    const int descriptor = layout.descriptorSize();
    quint64 dataCursor = baseAddress + static_cast<quint64>(needed);
    RttControlBlock block;
    block.address = baseAddress;
    block.pointerSize = pointerSize;
    block.bufferLayout = bufferLayout;
    block.maxUp = static_cast<int>(maxUp);
    block.maxDown = static_cast<int>(maxDown);

    for (int direction = 0; direction < 2; ++direction) {
        const bool isUp = direction == 0;
        const int count = isUp ? block.maxUp : block.maxDown;
        const QString directionName = isUp ? QStringLiteral("up") : QStringLiteral("down");
        for (int position = 0; position < count; ++position) {
            const int firstIndex = isUp ? 0 : block.maxUp;
            const int offset = ControlBlockHeaderSize + (firstIndex + position) * descriptor;
            const QString selector =
                QStringLiteral("%1 通道 %2").arg(directionName).arg(position);

            RttChannel channel;
            channel.index = position;
            channel.direction = directionName;
            channel.nameAddress =
                readPointer(blob, offset + fields.name, pointerSize, selector + QStringLiteral(" 名称"));
            if (channel.nameAddress == 0 || channel.nameAddress >= MaxAddress) {
                throw RttError(RttErrorKind::Layout,
                               QStringLiteral("%1：名称为空指针或地址超出 48 位").arg(selector));
            }
            const quint32 size = readU32(blob, offset + fields.size, selector + QStringLiteral(" Size"));
            if (size == 0 || size > static_cast<quint32>(MaxBufferSize)) {
                throw RttError(RttErrorKind::Layout,
                               QStringLiteral("%1：缓冲大小 %2 不合理").arg(selector).arg(size));
            }
            channel.size = static_cast<int>(size);
            channel.flags =
                readU32(blob, offset + fields.flags, selector + QStringLiteral(" Flags"));
            if ((channel.flags & 0xFF000000u) != 0) {
                throw RttError(RttErrorKind::Layout,
                               QStringLiteral("%1：Flags 0x%2 的高 8 位必须为 0")
                                   .arg(selector, QString::number(channel.flags, 16)));
            }
            const quint32 wr =
                readU32(blob, offset + fields.wr, selector + QStringLiteral(" WrOff"));
            const quint32 rd =
                readU32(blob, offset + fields.rd, selector + QStringLiteral(" RdOff"));
            checkedOffset(selector + QStringLiteral(" WrOff"), wr, channel.size);
            checkedOffset(selector + QStringLiteral(" RdOff"), rd, channel.size);

            if (fields.data < 0) {
                channel.dataAddress = dataCursor;
                dataCursor += static_cast<quint64>(channel.size);
            } else {
                channel.dataAddress =
                    readPointer(blob, offset + fields.data, pointerSize,
                                selector + QStringLiteral(" 缓冲数据"));
                if (channel.dataAddress == 0 || channel.dataAddress >= MaxAddress) {
                    throw RttError(RttErrorKind::Layout,
                                   QStringLiteral("%1：缓冲数据为空指针或地址超出 48 位")
                                       .arg(selector));
                }
            }
            channel.wrOffAddress = baseAddress + static_cast<quint64>(offset + fields.wr);
            channel.rdOffAddress = baseAddress + static_cast<quint64>(offset + fields.rd);
            (isUp ? block.up : block.down).append(channel);
        }
    }
    return block;
}

RttControlBlock detectControlBlock(const QByteArray &blob,
                                   quint64 baseAddress,
                                   std::optional<int> pointerSize,
                                   std::optional<BufferLayout> bufferLayout)
{
    if (pointerSize.has_value() && *pointerSize != 4 && *pointerSize != 8) {
        throw std::invalid_argument("pointerSize must be 4 or 8");
    }
    const QVector<int> sizes = pointerSize.has_value() ? QVector<int>{*pointerSize}
                                                      : QVector<int>{4, 8};
    const QVector<BufferLayout> layouts =
        bufferLayout.has_value() ? QVector<BufferLayout>{*bufferLayout}
                                 : QVector<BufferLayout>{BufferLayout::Simple, BufferLayout::Segger};
    QStringList failures;
    for (int size : sizes) {
        for (BufferLayout flavour : layouts) {
            try {
                return parseControlBlock(blob, baseAddress, size, flavour);
            } catch (const RttError &error) {
                if (error.kind() != RttErrorKind::Layout) {
                    throw;
                }
                failures.append(QStringLiteral("%1 位 %2: %3")
                                    .arg(size)
                                    .arg(bufferLayoutName(flavour), error.message()));
            }
        }
    }
    throw RttError(RttErrorKind::Layout,
                   QStringLiteral("找到了 RTT 签名，但没有一种布局能解析：%1")
                       .arg(failures.join(QStringLiteral("；"))));
}

QString readChannelName(const MemoryReader &reader, const RttChannel &channel, int limit)
{
    return readName(reader, channel.nameAddress, limit);
}

RttControlBlock resolveChannelNames(const RttControlBlock &block,
                                    const MemoryReader &reader,
                                    int limit)
{
    RttControlBlock resolved = block;
    for (RttChannel &channel : resolved.up) {
        channel.name = readName(reader, channel.nameAddress, limit);
    }
    for (RttChannel &channel : resolved.down) {
        channel.name = readName(reader, channel.nameAddress, limit);
    }
    return resolved;
}

} // namespace egt::rtt
