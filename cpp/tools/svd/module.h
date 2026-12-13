#pragma once

#include "platform/ToolModule.h"

#include <memory>

namespace egt {

/// The CMSIS-SVD register viewer (one pane, no hardware access).
std::unique_ptr<IToolModule> createSvdModule();

} // namespace egt
