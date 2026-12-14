#pragma once

#include "headless/src/Runner.h"

#include <QByteArray>
#include <QJsonObject>
#include <QString>

namespace egt::headless {

/// Machine-readable run summary:
/// `{schema, tool, plan, run, results}`. `run.state` is
/// idle/running/stopping/finished/stopped/error; `run.status` is the CLI
/// verdict passed/failed/setup_error.
QJsonObject runJsonObject(const RunResult &result);

/// JUnit XML for the same run. Executed steps become `<testcase>` entries,
/// steps the run never reached become `<skipped/>`, and a run-level error
/// becomes an `<error>` case. A timeout is reported in `<system-err>`.
QByteArray junitXml(const RunResult &result);

/// Write `data` to `path`, creating the parent directory when needed.
bool writeTextFile(const QString &path, const QByteArray &data, QString *error);

} // namespace egt::headless
