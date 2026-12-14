#pragma once

#include "tools/modbus/application/dtos.h"

#include <QString>

namespace egt::modbus::messages {

QString serviceClosed();
QString alreadyActive();
QString notConnected();
QString busy();
QString queueFull(int capacity);
QString invalidConfig(const QString &detail);

QString configLabel(const ModbusConnectionConfig &config);
QString connected(const ModbusConnectionConfig &config);
QString disconnected();

QString openFailed(const ModbusConnectionConfig &config, const QString &detail);
QString sendFailed(const QString &detail);
QString receiveFailed(const QString &detail);
QString peerClosed();
QString timeout(const ModbusRequest &request, int timeoutMs);
QString protocolError(const QString &detail);

QString requestSent(const ModbusRequest &request, int frameBytes, quint16 transactionId);
QString responseReceived(const ModbusResponse &response);
QString exceptionReceived(const ModbusResponse &response);
QString transactionMismatch(quint16 expected, quint16 actual);
QString strayResponse(quint16 transactionId);
QString noiseDropped(int bytes);
QString invalidFrames(quint64 frames);

QString rtuNoSource();
QString serialSessionMissing(const QString &sessionId);
QString serialOpenFailed(const QString &endpoint, const QString &detail);

} // namespace egt::modbus::messages
