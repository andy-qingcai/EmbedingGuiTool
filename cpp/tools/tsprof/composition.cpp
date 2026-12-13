#include "tools/tsprof/composition.h"

#include "tools/tsprof/application/service.h"
#include "tools/tsprof/infrastructure/file_reader.h"

namespace egt::tsprof {

std::unique_ptr<ITsprofApi> createDefaultApi(qint64 maxFileBytes)
{
    DecodeLimits limits;
    limits.maxBytes = maxFileBytes;
    return std::make_unique<TsprofService>(std::make_shared<TsprofFileReader>(maxFileBytes),
                                           limits);
}

} // namespace egt::tsprof
