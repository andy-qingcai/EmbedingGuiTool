#pragma once

#include <memory>

namespace egt {

class IToolModule;

/// The RTT terminal tool: a GDB-Server-backed SEGGER RTT client. The module
/// adds its pane on activation and stops its worker on deactivation; it never
/// opens a socket until the user presses 「连接」.
std::unique_ptr<IToolModule> createRttModule();

} // namespace egt
