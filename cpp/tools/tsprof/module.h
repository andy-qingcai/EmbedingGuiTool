#pragma once

#include "platform/ToolModule.h"

#include <memory>

namespace egt::tsprof {

inline constexpr const char *kPaneId = "tsprof.main";
inline constexpr const char *kToolTitle = "时间戳剖析";

} // namespace egt::tsprof

namespace egt {

/// Factory of the timestamp-trace tool module. The composition root creates it
/// explicitly; there is no plugin loader in the default build.
std::unique_ptr<IToolModule> createTsprofModule();

} // namespace egt
