#pragma once

#include <stdexcept>
#include <string>

namespace egt::modbus {

/// Base class of every domain failure of the Modbus context.
class ModbusError : public std::runtime_error {
public:
    explicit ModbusError(const std::string &message) : std::runtime_error(message) {}
};

/// The caller supplied an address, quantity, value or PDU that cannot exist.
class ModbusValidationError final : public ModbusError {
public:
    explicit ModbusValidationError(const std::string &message) : ModbusError(message) {}
};

/// A peer payload violates the Modbus framing or PDU rules.
class ModbusProtocolError final : public ModbusError {
public:
    explicit ModbusProtocolError(const std::string &message) : ModbusError(message) {}
};

} // namespace egt::modbus
