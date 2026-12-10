#pragma once

#include "platform/ToolModule.h"

namespace egt {

std::unique_ptr<IToolModule> createSerialModule();

} // namespace egt
