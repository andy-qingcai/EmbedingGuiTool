#pragma once

#include "platform/ToolModule.h"

#include <memory>

namespace egt {

/// Factory of the BLE-bridge tool module. The composition root creates it
/// explicitly; there is no plugin loader in the default build.
std::unique_ptr<IToolModule> createBleBridgeModule();

} // namespace egt
