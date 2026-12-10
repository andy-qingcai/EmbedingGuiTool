#pragma once

#include <memory>

namespace egt {

class IToolModule;

/// Factory registered by the composition root: the socket tool, ready to
/// activate. Constructing the module opens no socket and starts no thread.
std::unique_ptr<IToolModule> createSocketModule();

} // namespace egt
