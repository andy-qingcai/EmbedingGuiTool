#pragma once

#include <memory>

namespace egt {

class IToolModule;

/// The GDB debug tool: an offline-testable RSP client for pyOCD / OpenOCD /
/// J-Link GDB Servers. The module adds its pane on activation and stops its
/// worker on deactivation; it never opens a socket until the user presses
/// 「连接」.
std::unique_ptr<IToolModule> createDebugModule();

} // namespace egt
