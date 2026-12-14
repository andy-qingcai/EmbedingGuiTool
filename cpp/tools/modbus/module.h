#pragma once

#include <memory>

namespace egt {

class IToolModule;

/// Built-in Modbus master/console tool.
std::unique_ptr<IToolModule> createModbusModule();

} // namespace egt
