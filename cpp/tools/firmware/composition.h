#pragma once

#include "tools/firmware/application/facade.h"
#include "tools/firmware/application/ports.h"

#include <memory>

namespace egt::firmware {

/// The tool-local object graph: the worker service over the bounded file
/// reader and the infrastructure sniffer.
///
/// This header sits at the tool root and not in a layer: it is the one place in
/// this context allowed to know both the application service and its
/// infrastructure adapters. The display imports only the module and the facade.
std::unique_ptr<IFirmwareApi> createDefaultApi(qint64 maxFileBytes = kMaxFileBytes);

} // namespace egt::firmware
