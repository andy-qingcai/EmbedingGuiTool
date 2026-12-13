#pragma once

#include "tools/probe/domain/ProbeCommand.h"
#include "tools/probe/domain/ProbeTypes.h"

#include <QString>

/// User-visible Chinese sentences of the probe application layer. The pane
/// never composes process-level text itself.
namespace egt::probe::messages {

QString serverStarting(ProbeBackend backend, const ProbeCommand &command);
QString serverStarted(const QString &logPath);
QString serverStopping();
QString serverStopped(int exitCode);
QString serverExitedUnexpectedly(int exitCode, const QString &summary);

QString flashStarting(const ProbeCommand &command);
QString flashSucceeded(const QString &logPath);
QString flashFailed(int exitCode, const QString &summary);
QString flashFailedToStart(const QString &reason);

QString serviceClosed();
QString serverAlreadyRunning();
QString serverNotRunning();
QString flashAlreadyRunning();
QString stopServerBeforeFlash();

} // namespace egt::probe::messages
