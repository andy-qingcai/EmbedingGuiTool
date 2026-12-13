#pragma once

#include "tools/fwmerge/application/facade.h"
#include "tools/fwmerge/application/ports.h"

#include <memory>

namespace egt::fwmerge {

/// The tool-local object graph: the synchronous service over the QFile store.
/// The display imports only the module and the facade.
std::unique_ptr<IFwmergeApi> createDefaultApi(qint64 maxFileBytes = kMaxSourceFileBytes);

} // namespace egt::fwmerge
