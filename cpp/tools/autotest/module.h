#pragma once

#include "platform/ToolModule.h"

#include <memory>

namespace egt {

/// The production-test automation tool (one plan, one pane).
std::unique_ptr<IToolModule> createAutotestModule();

} // namespace egt
