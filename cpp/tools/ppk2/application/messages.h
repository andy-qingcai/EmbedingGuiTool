#pragma once

#include <QString>

namespace egt::ppk2::application::messages {

/// User-visible texts of the PPK2 tool (Chinese), centralised for i18n.
QString openFailed(const QString &port, const QString &reason);
QString commandFailed(const QString &action, const QString &reason);
QString readFailed(const QString &reason);
QString deviceLost(const QString &reason);
QString internalError(const QString &reason);
QString captureFailed(const QString &reason);
QString captureStartFailed(const QString &reason);
QString serviceClosed();
QString connectWrongState(const QString &state);
QString configWrongState(const QString &action, const QString &state);
QString vddWrongState(const QString &state);
QString stopWrongState();
QString modeRequired();
QString sourceVoltageRequired();
QString dutPowerNeedsConfirmation();
QString powerOffUnconfirmed(const QString &reason);
QString sourceVoltageNeedsConfirmation(int millivolts);
QString resistorRangeInvalid(int range);
QString discoverTimeout();
QString discoverFailed(const QString &reason);
QString discoverWhileMeasuring();
QString captureUnavailable();
QString shutdownCaptureUnfinished(double waitedS);
QString shutdownWorkerBusy(double waitedS);

} // namespace egt::ppk2::application::messages
