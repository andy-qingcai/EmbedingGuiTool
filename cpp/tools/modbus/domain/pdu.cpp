#include "tools/modbus/domain/pdu.h"

#include <QStringList>

#include <algorithm>

namespace egt::modbus {
namespace {

constexpr quint16 kCoilOn = 0xFF00;
constexpr quint16 kCoilOff = 0x0000;

void requireByteRange(int value, const char *name, int minimum, int maximum)
{
    if (value < minimum || value > maximum) {
        throw ModbusValidationError(
            QStringLiteral("%1 必须在 %2–%3 之间，当前为 %4")
                .arg(QString::fromUtf8(name))
                .arg(minimum)
                .arg(maximum)
                .arg(value)
                .toStdString());
    }
}

void requireUnitId(int unitId)
{
    // 0 is the RTU broadcast address; 255 is legal on a TCP gateway. Both are
    // encodable, so only the byte range is refused here.
    requireByteRange(unitId, "单元 ID", 0, 255);
}

void requireAddressRange(int address, int quantity)
{
    requireByteRange(address, "地址", 0, 0xFFFF);
    if (quantity < 1) {
        throw ModbusValidationError(
            QStringLiteral("数量必须至少为 1，当前为 %1").arg(quantity).toStdString());
    }
    if (static_cast<qint64>(address) + quantity - 1 > 0xFFFF) {
        throw ModbusValidationError(
            QStringLiteral("地址 %1 加数量 %2 越过 65535").arg(address).arg(quantity).toStdString());
    }
}

void requirePduSize(const QByteArray &pdu)
{
    if (pdu.size() > MaxPduBytes) {
        throw ModbusValidationError(
            QStringLiteral("PDU 长度 %1 超过 %2 字节上限")
                .arg(pdu.size())
                .arg(MaxPduBytes)
                .toStdString());
    }
}

QByteArray wordBytes(quint16 value)
{
    QByteArray bytes;
    bytes.reserve(2);
    bytes.append(static_cast<char>((value >> 8) & 0xFF));
    bytes.append(static_cast<char>(value & 0xFF));
    return bytes;
}

quint16 readWord(const QByteArray &bytes, qsizetype offset)
{
    return static_cast<quint16>((static_cast<quint8>(bytes.at(offset)) << 8)
                                | static_cast<quint8>(bytes.at(offset + 1)));
}

void requirePduAtLeast(const QByteArray &pdu, int minimum, const QString &what)
{
    if (pdu.size() < minimum) {
        throw ModbusProtocolError(
            QStringLiteral("%1 只有 %2 字节，至少需要 %3 字节")
                .arg(what)
                .arg(pdu.size())
                .arg(minimum)
                .toStdString());
    }
}

QString joinedCoils(const QList<bool> &values)
{
    QStringList parts;
    const int limit = std::min<int>(static_cast<int>(values.size()), 32);
    for (int index = 0; index < limit; ++index) {
        parts.append(values.at(index) ? QStringLiteral("1") : QStringLiteral("0"));
    }
    if (values.size() > limit) {
        parts.append(QStringLiteral("…"));
    }
    return parts.join(QLatin1Char(','));
}

QString joinedRegisters(const QList<quint16> &values)
{
    QStringList parts;
    const int limit = std::min<int>(static_cast<int>(values.size()), 32);
    for (int index = 0; index < limit; ++index) {
        parts.append(QString::number(values.at(index)));
    }
    if (values.size() > limit) {
        parts.append(QStringLiteral("…"));
    }
    return parts.join(QLatin1Char(','));
}

} // namespace

QString functionCodeLabel(FunctionCode function)
{
    switch (function) {
    case FunctionCode::ReadCoils:
        return QStringLiteral("读线圈 (FC01)");
    case FunctionCode::ReadDiscreteInputs:
        return QStringLiteral("读离散输入 (FC02)");
    case FunctionCode::ReadHoldingRegisters:
        return QStringLiteral("读保持寄存器 (FC03)");
    case FunctionCode::ReadInputRegisters:
        return QStringLiteral("读输入寄存器 (FC04)");
    case FunctionCode::WriteSingleCoil:
        return QStringLiteral("写单线圈 (FC05)");
    case FunctionCode::WriteSingleRegister:
        return QStringLiteral("写单寄存器 (FC06)");
    case FunctionCode::WriteMultipleCoils:
        return QStringLiteral("写多线圈 (FC0F)");
    case FunctionCode::WriteMultipleRegisters:
        return QStringLiteral("写多寄存器 (FC10)");
    }
    return QStringLiteral("未知功能");
}

QString functionCodeShortName(FunctionCode function)
{
    switch (function) {
    case FunctionCode::ReadCoils:
        return QStringLiteral("读线圈");
    case FunctionCode::ReadDiscreteInputs:
        return QStringLiteral("读离散输入");
    case FunctionCode::ReadHoldingRegisters:
        return QStringLiteral("读保持寄存器");
    case FunctionCode::ReadInputRegisters:
        return QStringLiteral("读输入寄存器");
    case FunctionCode::WriteSingleCoil:
        return QStringLiteral("写单线圈");
    case FunctionCode::WriteSingleRegister:
        return QStringLiteral("写单寄存器");
    case FunctionCode::WriteMultipleCoils:
        return QStringLiteral("写多线圈");
    case FunctionCode::WriteMultipleRegisters:
        return QStringLiteral("写多寄存器");
    }
    return QStringLiteral("未知");
}

bool isReadFunction(FunctionCode function)
{
    switch (function) {
    case FunctionCode::ReadCoils:
    case FunctionCode::ReadDiscreteInputs:
    case FunctionCode::ReadHoldingRegisters:
    case FunctionCode::ReadInputRegisters:
        return true;
    default:
        return false;
    }
}

bool isCoilFunction(FunctionCode function)
{
    switch (function) {
    case FunctionCode::ReadCoils:
    case FunctionCode::ReadDiscreteInputs:
    case FunctionCode::WriteSingleCoil:
    case FunctionCode::WriteMultipleCoils:
        return true;
    default:
        return false;
    }
}

int maxReadQuantity(FunctionCode function)
{
    switch (function) {
    case FunctionCode::ReadCoils:
    case FunctionCode::ReadDiscreteInputs:
        return MaxReadCoils;
    case FunctionCode::ReadHoldingRegisters:
    case FunctionCode::ReadInputRegisters:
        return MaxReadRegisters;
    default:
        return 0;
    }
}

int maxWriteQuantity(FunctionCode function)
{
    switch (function) {
    case FunctionCode::WriteMultipleCoils:
        return MaxWriteCoils;
    case FunctionCode::WriteMultipleRegisters:
        return MaxWriteRegisters;
    default:
        return 0;
    }
}

quint8 functionCodeByte(FunctionCode function)
{
    switch (function) {
    case FunctionCode::ReadCoils:
    case FunctionCode::ReadDiscreteInputs:
    case FunctionCode::ReadHoldingRegisters:
    case FunctionCode::ReadInputRegisters:
    case FunctionCode::WriteSingleCoil:
    case FunctionCode::WriteSingleRegister:
    case FunctionCode::WriteMultipleCoils:
    case FunctionCode::WriteMultipleRegisters:
        return static_cast<quint8>(function);
    }
    throw ModbusValidationError("不支持的功能码");
}

FunctionCode functionCodeFromByte(quint8 byte)
{
    switch (byte) {
    case 0x01:
        return FunctionCode::ReadCoils;
    case 0x02:
        return FunctionCode::ReadDiscreteInputs;
    case 0x03:
        return FunctionCode::ReadHoldingRegisters;
    case 0x04:
        return FunctionCode::ReadInputRegisters;
    case 0x05:
        return FunctionCode::WriteSingleCoil;
    case 0x06:
        return FunctionCode::WriteSingleRegister;
    case 0x0F:
        return FunctionCode::WriteMultipleCoils;
    case 0x10:
        return FunctionCode::WriteMultipleRegisters;
    default:
        throw ModbusProtocolError(
            QStringLiteral("不支持的响应功能码 0x%1").arg(byte, 2, 16, QLatin1Char('0')).toStdString());
    }
}

ModbusRequest ModbusRequest::read(FunctionCode function, int unitId, int address, int quantity)
{
    ModbusRequest request;
    request.function = function;
    request.unitId = unitId;
    request.address = address;
    request.quantity = quantity;
    request.validate();
    return request;
}

ModbusRequest ModbusRequest::writeCoil(int unitId, int address, bool value)
{
    ModbusRequest request;
    request.function = FunctionCode::WriteSingleCoil;
    request.unitId = unitId;
    request.address = address;
    request.coilValue = value;
    request.validate();
    return request;
}

ModbusRequest ModbusRequest::writeRegister(int unitId, int address, quint16 value)
{
    ModbusRequest request;
    request.function = FunctionCode::WriteSingleRegister;
    request.unitId = unitId;
    request.address = address;
    request.registerValue = value;
    request.validate();
    return request;
}

ModbusRequest ModbusRequest::writeCoils(int unitId, int address, const QList<bool> &values)
{
    ModbusRequest request;
    request.function = FunctionCode::WriteMultipleCoils;
    request.unitId = unitId;
    request.address = address;
    request.coilValues = values;
    request.validate();
    return request;
}

ModbusRequest ModbusRequest::writeRegisters(int unitId, int address,
                                            const QList<quint16> &values)
{
    ModbusRequest request;
    request.function = FunctionCode::WriteMultipleRegisters;
    request.unitId = unitId;
    request.address = address;
    request.registerValues = values;
    request.validate();
    return request;
}

int ModbusRequest::effectiveQuantity() const
{
    switch (function) {
    case FunctionCode::WriteMultipleCoils:
        return static_cast<int>(coilValues.size());
    case FunctionCode::WriteMultipleRegisters:
        return static_cast<int>(registerValues.size());
    case FunctionCode::WriteSingleCoil:
    case FunctionCode::WriteSingleRegister:
        return 1;
    default:
        return quantity;
    }
}

void ModbusRequest::validate() const
{
    requireUnitId(unitId);
    requireByteRange(address, "地址", 0, 0xFFFF);

    switch (function) {
    case FunctionCode::ReadCoils:
    case FunctionCode::ReadDiscreteInputs:
        requireAddressRange(address, quantity);
        if (quantity > MaxReadCoils) {
            throw ModbusValidationError(
                QStringLiteral("FC01/FC02 一次最多读 %1 个线圈，当前为 %2")
                    .arg(MaxReadCoils)
                    .arg(quantity)
                    .toStdString());
        }
        return;
    case FunctionCode::ReadHoldingRegisters:
    case FunctionCode::ReadInputRegisters:
        requireAddressRange(address, quantity);
        if (quantity > MaxReadRegisters) {
            throw ModbusValidationError(
                QStringLiteral("FC03/FC04 一次最多读 %1 个寄存器，当前为 %2")
                    .arg(MaxReadRegisters)
                    .arg(quantity)
                    .toStdString());
        }
        return;
    case FunctionCode::WriteSingleCoil:
        return;
    case FunctionCode::WriteSingleRegister:
        return;
    case FunctionCode::WriteMultipleCoils: {
        const int count = static_cast<int>(coilValues.size());
        if (count < 1) {
            throw ModbusValidationError("写多线圈至少要有一个值");
        }
        requireAddressRange(address, count);
        if (count > MaxWriteCoils) {
            throw ModbusValidationError(
                QStringLiteral("FC0F 一次最多写 %1 个线圈，当前为 %2")
                    .arg(MaxWriteCoils)
                    .arg(count)
                    .toStdString());
        }
        return;
    }
    case FunctionCode::WriteMultipleRegisters: {
        const int count = static_cast<int>(registerValues.size());
        if (count < 1) {
            throw ModbusValidationError("写多寄存器至少要有一个值");
        }
        requireAddressRange(address, count);
        if (count > MaxWriteRegisters) {
            throw ModbusValidationError(
                QStringLiteral("FC10 一次最多写 %1 个寄存器，当前为 %2")
                    .arg(MaxWriteRegisters)
                    .arg(count)
                    .toStdString());
        }
        return;
    }
    }
    throw ModbusValidationError("不支持的功能码");
}

QByteArray ModbusRequest::encodePdu() const
{
    validate();
    switch (function) {
    case FunctionCode::ReadCoils:
    case FunctionCode::ReadDiscreteInputs:
    case FunctionCode::ReadHoldingRegisters:
    case FunctionCode::ReadInputRegisters:
        return buildReadPdu(function, address, quantity);
    case FunctionCode::WriteSingleCoil:
        return buildWriteSingleCoilPdu(address, coilValue);
    case FunctionCode::WriteSingleRegister:
        return buildWriteSingleRegisterPdu(address, registerValue);
    case FunctionCode::WriteMultipleCoils:
        return buildWriteMultipleCoilsPdu(address, coilValues);
    case FunctionCode::WriteMultipleRegisters:
        return buildWriteMultipleRegistersPdu(address, registerValues);
    }
    throw ModbusValidationError("不支持的功能码");
}

QString ModbusRequest::summary() const
{
    const QString prefix = QStringLiteral("单元 %1 · %2")
                               .arg(unitId)
                               .arg(functionCodeShortName(function));
    switch (function) {
    case FunctionCode::ReadCoils:
    case FunctionCode::ReadDiscreteInputs:
    case FunctionCode::ReadHoldingRegisters:
    case FunctionCode::ReadInputRegisters:
        return QStringLiteral("%1 · 地址 %2 · 数量 %3").arg(prefix).arg(address).arg(quantity);
    case FunctionCode::WriteSingleCoil:
        return QStringLiteral("%1 · 地址 %2 = %3")
            .arg(prefix)
            .arg(address)
            .arg(coilValue ? QStringLiteral("ON") : QStringLiteral("OFF"));
    case FunctionCode::WriteSingleRegister:
        return QStringLiteral("%1 · 地址 %2 = %3")
            .arg(prefix)
            .arg(address)
            .arg(registerValue);
    case FunctionCode::WriteMultipleCoils:
        return QStringLiteral("%1 · 地址 %2 · %3 个值 [%4]")
            .arg(prefix)
            .arg(address)
            .arg(coilValues.size())
            .arg(joinedCoils(coilValues));
    case FunctionCode::WriteMultipleRegisters:
        return QStringLiteral("%1 · 地址 %2 · %3 个值 [%4]")
            .arg(prefix)
            .arg(address)
            .arg(registerValues.size())
            .arg(joinedRegisters(registerValues));
    }
    return prefix;
}

QByteArray buildReadPdu(FunctionCode function, int address, int quantity)
{
    if (!isReadFunction(function)) {
        throw ModbusValidationError("该功能码不是读功能");
    }
    requireAddressRange(address, quantity);
    const int limit = maxReadQuantity(function);
    if (quantity > limit) {
        throw ModbusValidationError(
            QStringLiteral("一次最多读 %1 项，当前为 %2").arg(limit).arg(quantity).toStdString());
    }
    QByteArray pdu;
    pdu.append(static_cast<char>(functionCodeByte(function)));
    pdu.append(wordBytes(static_cast<quint16>(address)));
    pdu.append(wordBytes(static_cast<quint16>(quantity)));
    requirePduSize(pdu);
    return pdu;
}

QByteArray buildWriteSingleCoilPdu(int address, bool value)
{
    requireByteRange(address, "地址", 0, 0xFFFF);
    QByteArray pdu;
    pdu.append(static_cast<char>(functionCodeByte(FunctionCode::WriteSingleCoil)));
    pdu.append(wordBytes(static_cast<quint16>(address)));
    pdu.append(wordBytes(value ? kCoilOn : kCoilOff));
    requirePduSize(pdu);
    return pdu;
}

QByteArray buildWriteSingleRegisterPdu(int address, quint16 value)
{
    requireByteRange(address, "地址", 0, 0xFFFF);
    QByteArray pdu;
    pdu.append(static_cast<char>(functionCodeByte(FunctionCode::WriteSingleRegister)));
    pdu.append(wordBytes(static_cast<quint16>(address)));
    pdu.append(wordBytes(value));
    requirePduSize(pdu);
    return pdu;
}

QByteArray buildWriteMultipleCoilsPdu(int address, const QList<bool> &values)
{
    const int count = static_cast<int>(values.size());
    if (count < 1) {
        throw ModbusValidationError("写多线圈至少要有一个值");
    }
    requireAddressRange(address, count);
    if (count > MaxWriteCoils) {
        throw ModbusValidationError(
            QStringLiteral("一次最多写 %1 个线圈，当前为 %2").arg(MaxWriteCoils).arg(count).toStdString());
    }
    const QByteArray packed = packCoils(values);
    QByteArray pdu;
    pdu.append(static_cast<char>(functionCodeByte(FunctionCode::WriteMultipleCoils)));
    pdu.append(wordBytes(static_cast<quint16>(address)));
    pdu.append(wordBytes(static_cast<quint16>(count)));
    pdu.append(static_cast<char>(packed.size()));
    pdu.append(packed);
    requirePduSize(pdu);
    return pdu;
}

QByteArray buildWriteMultipleRegistersPdu(int address, const QList<quint16> &values)
{
    const int count = static_cast<int>(values.size());
    if (count < 1) {
        throw ModbusValidationError("写多寄存器至少要有一个值");
    }
    requireAddressRange(address, count);
    if (count > MaxWriteRegisters) {
        throw ModbusValidationError(
            QStringLiteral("一次最多写 %1 个寄存器，当前为 %2")
                .arg(MaxWriteRegisters)
                .arg(count)
                .toStdString());
    }
    QByteArray pdu;
    pdu.append(static_cast<char>(functionCodeByte(FunctionCode::WriteMultipleRegisters)));
    pdu.append(wordBytes(static_cast<quint16>(address)));
    pdu.append(wordBytes(static_cast<quint16>(count)));
    pdu.append(static_cast<char>(count * 2));
    for (quint16 value : values) {
        pdu.append(wordBytes(value));
    }
    requirePduSize(pdu);
    return pdu;
}

QString ModbusResponse::summary() const
{
    if (exception) {
        return QStringLiteral("%1 · 异常 0x%2（%3）")
            .arg(functionCodeShortName(function))
            .arg(exceptionCode, 2, 16, QLatin1Char('0'))
            .arg(exceptionCodeLabel(exceptionCode));
    }
    const QString prefix = functionCodeShortName(function);
    switch (function) {
    case FunctionCode::ReadCoils:
    case FunctionCode::ReadDiscreteInputs:
        return QStringLiteral("%1 · 地址 %2 · %3 个线圈 [%4]")
            .arg(prefix)
            .arg(address)
            .arg(quantity)
            .arg(joinedCoils(coils));
    case FunctionCode::ReadHoldingRegisters:
    case FunctionCode::ReadInputRegisters:
        return QStringLiteral("%1 · 地址 %2 · %3 个寄存器 [%4]")
            .arg(prefix)
            .arg(address)
            .arg(quantity)
            .arg(joinedRegisters(registers));
    case FunctionCode::WriteSingleCoil:
        return QStringLiteral("%1 · 地址 %2 = %3")
            .arg(prefix)
            .arg(address)
            .arg(coils.value(0) ? QStringLiteral("ON") : QStringLiteral("OFF"));
    case FunctionCode::WriteSingleRegister:
        return QStringLiteral("%1 · 地址 %2 = %3")
            .arg(prefix)
            .arg(address)
            .arg(registers.value(0));
    case FunctionCode::WriteMultipleCoils:
        return QStringLiteral("%1 · 地址 %2 · 已写 %3 个线圈")
            .arg(prefix)
            .arg(address)
            .arg(quantity);
    case FunctionCode::WriteMultipleRegisters:
        return QStringLiteral("%1 · 地址 %2 · 已写 %3 个寄存器")
            .arg(prefix)
            .arg(address)
            .arg(quantity);
    }
    return prefix;
}

ModbusResponse parseResponse(const ModbusRequest &request, const QByteArray &pdu)
{
    request.validate();
    if (pdu.isEmpty()) {
        throw ModbusProtocolError("响应 PDU 为空");
    }
    if (pdu.size() > MaxPduBytes) {
        throw ModbusProtocolError(
            QStringLiteral("响应 PDU 长度 %1 超过 %2 字节").arg(pdu.size()).arg(MaxPduBytes).toStdString());
    }

    const quint8 functionByte = static_cast<quint8>(pdu.at(0));
    const quint8 expectedByte = functionCodeByte(request.function);

    ModbusResponse response;
    response.function = request.function;
    response.rawPdu = pdu;

    if ((functionByte & 0x80) != 0) {
        if ((functionByte & 0x7F) != expectedByte) {
            throw ModbusProtocolError(
                QStringLiteral("异常响应对应功能码 0x%1，请求是 0x%2")
                    .arg(functionByte & 0x7F, 2, 16, QLatin1Char('0'))
                    .arg(expectedByte, 2, 16, QLatin1Char('0'))
                    .toStdString());
        }
        if (pdu.size() != 2) {
            throw ModbusProtocolError(
                QStringLiteral("异常响应应为 2 字节，实际 %1 字节").arg(pdu.size()).toStdString());
        }
        const int code = static_cast<quint8>(pdu.at(1));
        if (code == 0) {
            throw ModbusProtocolError("异常响应码不能为 0");
        }
        response.exception = true;
        response.exceptionCode = code;
        return response;
    }

    if (functionByte != expectedByte) {
        throw ModbusProtocolError(
            QStringLiteral("响应功能码 0x%1 与请求 0x%2 不一致")
                .arg(functionByte, 2, 16, QLatin1Char('0'))
                .arg(expectedByte, 2, 16, QLatin1Char('0'))
                .toStdString());
    }

    switch (request.function) {
    case FunctionCode::ReadCoils:
    case FunctionCode::ReadDiscreteInputs: {
        requirePduAtLeast(pdu, 2, "线圈响应");
        const int byteCount = static_cast<quint8>(pdu.at(1));
        const int expectedBytes = (request.quantity + 7) / 8;
        if (byteCount != expectedBytes) {
            throw ModbusProtocolError(
                QStringLiteral("线圈响应字节数 %1 与数量 %2 应得的 %3 不一致")
                    .arg(byteCount)
                    .arg(request.quantity)
                    .arg(expectedBytes)
                    .toStdString());
        }
        if (pdu.size() != 2 + byteCount) {
            throw ModbusProtocolError(
                QStringLiteral("线圈响应长度 %1 与字节数 %2 不一致")
                    .arg(pdu.size())
                    .arg(byteCount)
                    .toStdString());
        }
        response.address = request.address;
        response.quantity = request.quantity;
        response.coils = unpackCoils(pdu.mid(2), request.quantity);
        return response;
    }
    case FunctionCode::ReadHoldingRegisters:
    case FunctionCode::ReadInputRegisters: {
        requirePduAtLeast(pdu, 2, "寄存器响应");
        const int byteCount = static_cast<quint8>(pdu.at(1));
        const int expectedBytes = request.quantity * 2;
        if (byteCount != expectedBytes) {
            throw ModbusProtocolError(
                QStringLiteral("寄存器响应字节数 %1 与数量 %2 应得的 %3 不一致")
                    .arg(byteCount)
                    .arg(request.quantity)
                    .arg(expectedBytes)
                    .toStdString());
        }
        if (pdu.size() != 2 + byteCount) {
            throw ModbusProtocolError(
                QStringLiteral("寄存器响应长度 %1 与字节数 %2 不一致")
                    .arg(pdu.size())
                    .arg(byteCount)
                    .toStdString());
        }
        response.address = request.address;
        response.quantity = request.quantity;
        response.registers = decodeRegisters(pdu.mid(2));
        return response;
    }
    case FunctionCode::WriteSingleCoil: {
        requirePduAtLeast(pdu, 5, "写单线圈响应");
        if (pdu.size() != 5) {
            throw ModbusProtocolError(
                QStringLiteral("写单线圈响应应为 5 字节，实际 %1 字节").arg(pdu.size()).toStdString());
        }
        const int address = readWord(pdu, 1);
        const quint16 value = readWord(pdu, 3);
        if (value != kCoilOn && value != kCoilOff) {
            throw ModbusProtocolError(
                QStringLiteral("写单线圈回显值 0x%1 非法")
                    .arg(value, 4, 16, QLatin1Char('0'))
                    .toStdString());
        }
        if (address != request.address || (value == kCoilOn) != request.coilValue) {
            throw ModbusProtocolError("写单线圈回显与请求不一致");
        }
        response.address = address;
        response.quantity = 1;
        response.coils = {value == kCoilOn};
        return response;
    }
    case FunctionCode::WriteSingleRegister: {
        requirePduAtLeast(pdu, 5, "写单寄存器响应");
        if (pdu.size() != 5) {
            throw ModbusProtocolError(
                QStringLiteral("写单寄存器响应应为 5 字节，实际 %1 字节").arg(pdu.size()).toStdString());
        }
        const int address = readWord(pdu, 1);
        const quint16 value = readWord(pdu, 3);
        if (address != request.address || value != request.registerValue) {
            throw ModbusProtocolError("写单寄存器回显与请求不一致");
        }
        response.address = address;
        response.quantity = 1;
        response.registers = {value};
        return response;
    }
    case FunctionCode::WriteMultipleCoils: {
        requirePduAtLeast(pdu, 5, "写多线圈响应");
        if (pdu.size() != 5) {
            throw ModbusProtocolError(
                QStringLiteral("写多线圈响应应为 5 字节，实际 %1 字节").arg(pdu.size()).toStdString());
        }
        const int address = readWord(pdu, 1);
        const int quantity = readWord(pdu, 3);
        const int expected = static_cast<int>(request.coilValues.size());
        if (address != request.address || quantity != expected) {
            throw ModbusProtocolError("写多线圈回显与请求不一致");
        }
        response.address = address;
        response.quantity = quantity;
        response.coils = request.coilValues;
        return response;
    }
    case FunctionCode::WriteMultipleRegisters: {
        requirePduAtLeast(pdu, 5, "写多寄存器响应");
        if (pdu.size() != 5) {
            throw ModbusProtocolError(
                QStringLiteral("写多寄存器响应应为 5 字节，实际 %1 字节").arg(pdu.size()).toStdString());
        }
        const int address = readWord(pdu, 1);
        const int quantity = readWord(pdu, 3);
        const int expected = static_cast<int>(request.registerValues.size());
        if (address != request.address || quantity != expected) {
            throw ModbusProtocolError("写多寄存器回显与请求不一致");
        }
        response.address = address;
        response.quantity = quantity;
        response.registers = request.registerValues;
        return response;
    }
    }
    throw ModbusProtocolError("不支持的功能码");
}

QByteArray buildExceptionPdu(FunctionCode function, int exceptionCode)
{
    requireByteRange(exceptionCode, "异常码", 1, 255);
    QByteArray pdu;
    pdu.append(static_cast<char>(functionCodeByte(function) | 0x80));
    pdu.append(static_cast<char>(exceptionCode));
    return pdu;
}

QString exceptionCodeLabel(int code)
{
    switch (code) {
    case 1:
        return QStringLiteral("非法功能");
    case 2:
        return QStringLiteral("非法数据地址");
    case 3:
        return QStringLiteral("非法数据值");
    case 4:
        return QStringLiteral("从站设备故障");
    case 5:
        return QStringLiteral("确认");
    case 6:
        return QStringLiteral("从站设备忙");
    case 7:
        return QStringLiteral("否定确认");
    case 8:
        return QStringLiteral("内存奇偶校验错误");
    case 10:
        return QStringLiteral("网关路径不可用");
    case 11:
        return QStringLiteral("网关目标设备无响应");
    default:
        return QStringLiteral("未知异常 %1").arg(code);
    }
}

QByteArray packCoils(const QList<bool> &values)
{
    const int count = static_cast<int>(values.size());
    QByteArray bytes;
    bytes.resize((count + 7) / 8);
    for (int index = 0; index < count; ++index) {
        if (values.at(index)) {
            const int byteIndex = index / 8;
            bytes[byteIndex] = static_cast<char>(static_cast<quint8>(bytes.at(byteIndex))
                                                 | (1u << (index % 8)));
        }
    }
    return bytes;
}

QList<bool> unpackCoils(const QByteArray &bytes, int count)
{
    if (count < 0) {
        throw ModbusValidationError("线圈数量不能为负");
    }
    const int required = (count + 7) / 8;
    if (bytes.size() < required) {
        throw ModbusProtocolError(
            QStringLiteral("线圈数据 %1 字节不足以解出 %2 位").arg(bytes.size()).arg(count).toStdString());
    }
    QList<bool> values;
    values.reserve(count);
    for (int index = 0; index < count; ++index) {
        const quint8 byte = static_cast<quint8>(bytes.at(index / 8));
        values.append((byte & (1u << (index % 8))) != 0);
    }
    return values;
}

QList<quint16> decodeRegisters(const QByteArray &bytes)
{
    if (bytes.size() % 2 != 0) {
        throw ModbusProtocolError(
            QStringLiteral("寄存器数据长度 %1 不是偶数").arg(bytes.size()).toStdString());
    }
    QList<quint16> values;
    values.reserve(bytes.size() / 2);
    for (qsizetype index = 0; index < bytes.size(); index += 2) {
        values.append(readWord(bytes, index));
    }
    return values;
}

} // namespace egt::modbus
