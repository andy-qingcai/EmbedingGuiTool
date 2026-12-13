#include "tools/fwmerge/composition.h"

#include "tools/fwmerge/application/service.h"
#include "tools/fwmerge/infrastructure/file_store.h"

namespace egt::fwmerge {

std::unique_ptr<IFwmergeApi> createDefaultApi(qint64 maxFileBytes)
{
    return std::make_unique<FwmergeService>(std::make_shared<FileImageStore>(maxFileBytes));
}

} // namespace egt::fwmerge
