#pragma once

#include <memory>

namespace egt {

class IToolModule;

/// The host-side AMSP IMU monitor ("IMU 调试").
std::unique_ptr<IToolModule> createImuModule();

} // namespace egt
