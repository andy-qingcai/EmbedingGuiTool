#include "tools/modbus/application/dtos.h"

namespace egt::modbus {

QString modbusModeLabel(ModbusMode mode)
{
    return mode == ModbusMode::Tcp ? QStringLiteral("TCP") : QStringLiteral("RTU");
}

QString modbusLinkStateLabel(ModbusLinkState state)
{
    switch (state) {
    case ModbusLinkState::Idle:
        return QStringLiteral("未连接");
    case ModbusLinkState::Connecting:
        return QStringLiteral("连接中…");
    case ModbusLinkState::Connected:
        return QStringLiteral("已连接");
    }
    return QStringLiteral("未知");
}

bool modbusLinkIsActive(ModbusLinkState state)
{
    return state != ModbusLinkState::Idle;
}

QString modbusLogLevelLabel(ModbusLogLevel level)
{
    switch (level) {
    case ModbusLogLevel::Info:
        return QStringLiteral("信息");
    case ModbusLogLevel::Warning:
        return QStringLiteral("警告");
    case ModbusLogLevel::Error:
        return QStringLiteral("错误");
    }
    return QStringLiteral("信息");
}

} // namespace egt::modbus
