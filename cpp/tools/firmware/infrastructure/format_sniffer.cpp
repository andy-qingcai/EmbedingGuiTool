#include "tools/firmware/infrastructure/format_sniffer.h"

#include <QString>

namespace egt::firmware {

FirmwareFormat sniffFormat(const QByteArray &bytes)
{
    if (bytes.size() >= 4 && bytes.left(4) == QByteArray("\x7f" "ELF", 4)) {
        return FirmwareFormat::Elf;
    }
    const qsizetype probe = bytes.size() < 4096 ? bytes.size() : 4096;
    if (bytes.left(probe).contains('\0')) {
        return FirmwareFormat::Unknown;
    }
    const QString text = QString::fromUtf8(bytes);
    if (text.contains(QStringLiteral("Memory Configuration"))
        || text.contains(QStringLiteral("Linker script and memory map"))) {
        return FirmwareFormat::Map;
    }
    return FirmwareFormat::Unknown;
}

} // namespace egt::firmware
