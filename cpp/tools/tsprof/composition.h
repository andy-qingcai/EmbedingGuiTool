#pragma once

#include "tools/tsprof/application/facade.h"
#include "tools/tsprof/application/ports.h"

#include <memory>

namespace egt::tsprof {

/// The tool-local object graph: the worker service over the bounded file
/// reader.
///
/// This header sits at the tool root, not in a layer: it is the one place in
/// this context allowed to know both the application service and its
/// infrastructure adapter. The display imports only the module and the facade.
std::unique_ptr<ITsprofApi> createDefaultApi(qint64 maxFileBytes = kMaxFileBytes);

} // namespace egt::tsprof
