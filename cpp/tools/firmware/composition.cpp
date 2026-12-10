#include "tools/firmware/composition.h"

#include "tools/firmware/application/service.h"
#include "tools/firmware/infrastructure/file_reader.h"
#include "tools/firmware/infrastructure/format_sniffer.h"

namespace egt::firmware {

std::unique_ptr<IFirmwareApi> createDefaultApi(qint64 maxFileBytes)
{
    return std::make_unique<FirmwareService>(
        std::make_shared<FirmwareFileReader>(maxFileBytes),
        [](const QByteArray &bytes) { return sniffFormat(bytes); });
}

} // namespace egt::firmware
