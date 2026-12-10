#pragma once

#include "platform/ToolRegistry.h"

namespace egt {

/// Built-in tool modules in activity-bar order. The composition root is the
/// only place that knows every tool; tools never include each other.
ToolRegistry makeBuiltinTools();

} // namespace egt
