#pragma once

#include <QString>

/// User-visible Chinese sentences of the GDB debug application layer. The
/// service builds snapshot errors and log lines here, so the pane never
/// composes protocol-level text.
namespace egt::debug::messages {

QString connecting(const QString &host, int port);
QString connected(const QString &host, int port);
QString connectFailed(const QString &host, int port, const QString &reason);
QString disconnected();

QString notConnected();
QString targetRunning(const QString &what);
QString alreadyHalted();
QString alreadyRunning();
QString commandQueueFull();
QString serviceClosed();
QString disconnectBusy(double waitedSeconds);
QString workerBusy(double waitedSeconds);
QString internalError(const QString &reason);

QString registersRead(int count);
QString registersShort(int count);
QString memoryRead(quint64 address, int bytes);
QString memoryWrite(quint64 address, int bytes);
QString breakpointSet(quint64 address, bool hardware);
QString breakpointCleared(quint64 address, bool hardware);
QString breakpointExists(quint64 address, bool hardware);
QString monitorSent(const QString &command);
QString monitorNoOutput();
QString resetDone(const QString &note);

QString elfLoaded(const QString &path, int count, const QString &table);
QString elfLoadFailed(const QString &path, const QString &reason);
QString elfCleared();
QString elfTruncated(int limit);

} // namespace egt::debug::messages
