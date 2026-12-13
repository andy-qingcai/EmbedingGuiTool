#include "tools/fwmerge/domain/binary.h"

#include "tools/fwmerge/domain/errors.h"

#include <QString>

#include <cstring>

namespace egt::fwmerge {
namespace {

constexpr quint64 kAddressSpace = quint64(1) << 32;

} // namespace

SparseImage loadBinary(const QByteArray &bytes, quint32 baseAddress)
{
    if (bytes.isEmpty()) {
        throw BinaryError(QStringLiteral("BIN 文件为空"));
    }
    if (quint64(bytes.size()) > kMaxImageBytes) {
        throw BinaryError(QStringLiteral("BIN 文件过大：%1 字节（上限 %2 字节）")
                              .arg(bytes.size())
                              .arg(kMaxImageBytes));
    }
    if (quint64(baseAddress) + quint64(bytes.size()) > kAddressSpace) {
        throw BinaryError(QStringLiteral("起始地址 0x%1 加 %2 字节超出 32 位地址范围")
                              .arg(QString::number(baseAddress, 16).toUpper())
                              .arg(bytes.size()));
    }
    SparseImage image;
    image.insert(baseAddress, bytes);
    return image;
}

QByteArray toBinary(const SparseImage &image, const BinWriteOptions &options)
{
    if (image.isEmpty()) {
        throw BinaryError(QStringLiteral("镜像为空，无法导出 BIN"));
    }
    const quint32 first = *image.firstAddress();
    const quint32 last = *image.lastAddress();
    if (options.baseAddress > first) {
        throw BinaryError(QStringLiteral("起始地址 0x%1 高于镜像最小地址 0x%2")
                              .arg(QString::number(options.baseAddress, 16).toUpper())
                              .arg(QString::number(first, 16).toUpper()));
    }

    const quint64 size = quint64(last) + 1 - quint64(options.baseAddress);
    if (size > kMaxImageBytes) {
        throw BinaryError(QStringLiteral("BIN 导出大小超过 %1 MiB 上限（%2 字节）")
                              .arg(kMaxImageBytes >> 20)
                              .arg(size));
    }

    const QList<ImageRange> ranges = image.ranges();
    if (options.gapPolicy == BinGapPolicy::Reject) {
        if (ranges.size() != 1 || ranges.first().address != options.baseAddress) {
            throw BinaryError(
                QStringLiteral("镜像不是从起始地址开始的连续数据，无法按“不填充空洞”导出 BIN；"
                               "请改选填充 0x00 或 0xFF"));
        }
    }

    const char fill = options.gapPolicy == BinGapPolicy::FillErase ? char(0xFF) : char(0x00);
    QByteArray out(qsizetype(size), fill);
    for (const ImageRange &range : ranges) {
        const qsizetype offset = qsizetype(quint64(range.address) - quint64(options.baseAddress));
        std::memcpy(out.data() + offset, range.data.constData(), size_t(range.data.size()));
    }
    return out;
}

} // namespace egt::fwmerge
