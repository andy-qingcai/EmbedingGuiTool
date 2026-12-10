#pragma once

#include <memory>

namespace egt {

class IToolModule;

/// The PPK2 power-profiler tool, registered statically by the composition root.
std::unique_ptr<IToolModule> createPpk2Module();

} // namespace egt
