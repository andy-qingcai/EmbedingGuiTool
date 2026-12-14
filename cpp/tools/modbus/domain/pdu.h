#pragma once

#include "tools/modbus/domain/errors.h"

#include <QByteArray>
#include <QList>
#include <QString>

#include <optional>

namespace egt::modbus {

/// Modbus function codes supported by this console.
enum class FunctionCode : quint8 {
    ReadCoils = 0x01,
    ReadDiscreteInputs = 0x02,
    ReadHoldingRegisters = 0x03,
    ReadInputRegisters = 0x04,
    WriteSingleCoil = 0x05,
    WriteSingleRegister = 0x06,
    WriteMultipleCoils = 0x0F,
    WriteMultipleRegisters = 0x10,
};

/// PDU size limit of a Modbus request/response (function + data).
constexpr int MaxPduBytes = 253;
constexpr int MaxReadCoils = 2000;
constexpr int MaxReadRegisters = 125;
constexpr int MaxWriteCoils = 1968;
constexpr int MaxWriteRegisters = 123;

QString functionCodeLabel(FunctionCode function);
QString functionCodeShortName(FunctionCode function);
bool isReadFunction(FunctionCode function);
bool isCoilFunction(FunctionCode function);
int maxReadQuantity(FunctionCode function);
int maxWriteQuantity(FunctionCode function);

/// Encode a function code byte. Only the eight supported codes are accepted.
quint8 functionCodeByte(FunctionCode function);
FunctionCode functionCodeFromByte(quint8 byte);

/// One validated request. Multi-write requests carry the values themselves;
/// `quantity` is only consulted by the read functions.
struct ModbusRequest {
    FunctionCode function = FunctionCode::ReadHoldingRegisters;
    int unitId = 1;
    int address = 0;
    int quantity = 1;
    bool coilValue = false;
    quint16 registerValue = 0;
    QList<bool> coilValues;
    QList<quint16> registerValues;

    static ModbusRequest read(FunctionCode function, int unitId, int address, int quantity);
    static ModbusRequest writeCoil(int unitId, int address, bool value);
    static ModbusRequest writeRegister(int unitId, int address, quint16 value);
    static ModbusRequest writeCoils(int unitId, int address, const QList<bool> &values);
    static ModbusRequest writeRegisters(int unitId, int address,
                                        const QList<quint16> &values);

    /// Throw ModbusValidationError when the request cannot be encoded.
    void validate() const;

    /// Number of items the function touches (list size for multi writes).
    int effectiveQuantity() const;

    /// Function + data, without unit id and without CRC/MBAP.
    QByteArray encodePdu() const;

    /// One-line Chinese description used by the log and snapshot.
    QString summary() const;
};

/// Free PDU builders. They validate exactly like ModbusRequest::encodePdu().
QByteArray buildReadPdu(FunctionCode function, int address, int quantity);
QByteArray buildWriteSingleCoilPdu(int address, bool value);
QByteArray buildWriteSingleRegisterPdu(int address, quint16 value);
QByteArray buildWriteMultipleCoilsPdu(int address, const QList<bool> &values);
QByteArray buildWriteMultipleRegistersPdu(int address, const QList<quint16> &values);

/// A decoded response. `exception` responses only carry the exception code.
struct ModbusResponse {
    FunctionCode function = FunctionCode::ReadHoldingRegisters;
    bool exception = false;
    int exceptionCode = 0;
    int address = 0;
    int quantity = 0;
    QList<bool> coils;
    QList<quint16> registers;
    QByteArray rawPdu;

    QString summary() const;
};

/// Decode `pdu` against the request that produced it.
///
/// Throws ModbusProtocolError for a mismatched function, a byte count that
/// contradicts the request, a truncated payload or an invalid exception.
/// Exception responses are returned (not thrown): they are valid protocol
/// replies.
ModbusResponse parseResponse(const ModbusRequest &request, const QByteArray &pdu);

/// Build the two-byte exception PDU (used by fake servers and tests).
QByteArray buildExceptionPdu(FunctionCode function, int exceptionCode);

/// Chinese label of an exception code (1..11, unknown otherwise).
QString exceptionCodeLabel(int code);

/// Pack coils LSB-first, as Modbus FC01/FC02/FC0F require.
QByteArray packCoils(const QList<bool> &values);
QList<bool> unpackCoils(const QByteArray &bytes, int count);
QList<quint16> decodeRegisters(const QByteArray &bytes);

} // namespace egt::modbus
