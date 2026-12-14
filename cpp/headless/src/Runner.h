#pragma once

#include "tools/autotest/application/Dtos.h"
#include "tools/autotest/domain/Report.h"

#include <QList>
#include <QString>

namespace egt::headless {

/// One headless run request. The endpoint is always explicit: the CLI fills it
/// from `--source sim://...` or `--port <endpoint>`; nothing here opens a port
/// on its own.
struct RunRequest {
    QString planPath;
    QString planText;
    QString endpoint;
    int baudRate = 115200;
    /// Workspace root; reports go to `<workspace>/sessions/`.
    QString workspace;
    int timeoutMs = 300000;
    int repeat = 1;
    bool stopOnFail = true;
};

/// Outcome of `executePlan`. `SetupError` means no run started (bad plan,
/// unreadable file, source could not open); `Failed` means the run started but
/// did not pass, timed out, or ended with a runtime error.
struct RunResult {
    enum class Status { Passed, Failed, SetupError };

    Status status = Status::SetupError;
    QString error;
    bool timedOut = false;

    QString planPath;
    QString planName;
    int totalSteps = 0;
    int repeat = 1;
    bool stopOnFail = true;
    QString source;
    int baudRate = 115200;
    QString workspace;

    autotest::RunSnapshot snapshot;
    QList<autotest::StepResult> results;
    QString reportDir;
    qint64 durationMs = 0;

    /// 0 all pass; 1 failures/timeout/runtime error; 2 setup error.
    int exitCode() const;
    bool passed() const { return status == Status::Passed; }
};

/// Read a plan file with an explicit size bound (8 MiB).
bool readPlanFile(const QString &path, QString *text, QString *error);

/// Validate the plan with the autotest domain parser, open the named source
/// through the serial tool, run the plan on the existing autotest worker, and
/// return the collected verdicts. Blocking; pumps the Qt event loop in bounded
/// slices. Never opens a real port unless `request.endpoint` names one.
RunResult executePlan(const RunRequest &request);

} // namespace egt::headless
