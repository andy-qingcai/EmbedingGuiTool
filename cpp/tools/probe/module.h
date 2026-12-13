#pragma once

#include "platform/ToolModule.h"

#include <memory>

namespace egt {

/// The debug-probe tool: manages an external pyOCD/OpenOCD GDB Server and
/// flashes images through their command line. It never opens USB itself; the
/// external process owns the probe. Activation starts nothing.
std::unique_ptr<IToolModule> createProbeModule();

} // namespace egt
