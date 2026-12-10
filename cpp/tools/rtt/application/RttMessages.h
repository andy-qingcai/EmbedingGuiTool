#pragma once

#include <QString>

/// User-visible Chinese sentences of the RTT application layer. Everything the
/// service puts into ``snapshot().error`` or sends as an ``RttLogEvent`` is
/// built here, so the presentation layer never composes protocol-level text.
namespace egt::rtt::messages {

QString connecting(const QString &host, int port);
QString connected(const QString &host, int port);
QString connectFailed(const QString &host, int port, const QString &reason);
QString disconnected();

QString scanning(quint64 start, int size);
QString scanFound(quint64 address, int up, int down);
QString scanSignatureMissing(quint64 start, int size);
QString scanLayoutFailed(const QString &reason);
QString scanReadFailed(quint64 start, int size, const QString &reason);

QString notConnected();
QString notScanned();
QString noDownChannel(int index);
QString streamingStarted(int count);
QString streamingStopped();
QString writePartial(int channel, int written, int requested);
QString writeFailed(int channel, const QString &reason);
QString pollFailed(const QString &reason);
QString internalError(const QString &reason);
QString workerBusy(double waitedSeconds);
QString disconnectBusy(double waitedSeconds);
QString serviceClosed();
QString commandQueueFull();

} // namespace egt::rtt::messages
