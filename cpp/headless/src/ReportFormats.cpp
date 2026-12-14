#include "headless/src/ReportFormats.h"

#include "headless/src/Cli.h"
#include "tools/autotest/domain/Report.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QXmlStreamWriter>

#include <algorithm>
#include <cmath>

namespace egt::headless {
namespace {

QString stateName(autotest::RunState state)
{
    switch (state) {
    case autotest::RunState::Idle:
        return QStringLiteral("idle");
    case autotest::RunState::Running:
        return QStringLiteral("running");
    case autotest::RunState::Stopping:
        return QStringLiteral("stopping");
    case autotest::RunState::Finished:
        return QStringLiteral("finished");
    case autotest::RunState::Stopped:
        return QStringLiteral("stopped");
    case autotest::RunState::Error:
        return QStringLiteral("error");
    }
    return QStringLiteral("idle");
}

QString statusName(RunResult::Status status)
{
    switch (status) {
    case RunResult::Status::Passed:
        return QStringLiteral("passed");
    case RunResult::Status::Failed:
        return QStringLiteral("failed");
    case RunResult::Status::SetupError:
        return QStringLiteral("setup_error");
    }
    return QStringLiteral("setup_error");
}

QString verdictName(autotest::Verdict verdict)
{
    switch (verdict) {
    case autotest::Verdict::Pass:
        return QStringLiteral("PASS");
    case autotest::Verdict::Fail:
        return QStringLiteral("FAIL");
    case autotest::Verdict::Skip:
        return QStringLiteral("SKIP");
    }
    return QStringLiteral("FAIL");
}

QString hexText(const QByteArray &bytes)
{
    return QString::fromLatin1(bytes.toHex(' ').toUpper());
}

QString isoText(qint64 wallNs)
{
    if (wallNs <= 0) {
        return QString();
    }
    return QDateTime::fromMSecsSinceEpoch(wallNs / 1000000LL).toString(Qt::ISODateWithMs);
}

QString secondsText(qint64 milliseconds)
{
    return QString::number(std::max<qint64>(0, milliseconds) / 1000.0, 'f', 3);
}

int skippedCases(const RunResult &result)
{
    return std::max(0, result.snapshot.skipped);
}

bool runHasErrorCase(const RunResult &result)
{
    return result.snapshot.state == autotest::RunState::Error
        && result.snapshot.error.has_value();
}

} // namespace

QJsonObject runJsonObject(const RunResult &result)
{
    QJsonObject root;
    root.insert(QStringLiteral("schema"), QStringLiteral("egt-headless/run/v1"));

    QJsonObject tool;
    tool.insert(QStringLiteral("name"), QStringLiteral("egt_headless"));
    tool.insert(QStringLiteral("version"), QStringLiteral(EGT_HEADLESS_VERSION));
    root.insert(QStringLiteral("tool"), tool);

    QJsonObject plan;
    plan.insert(QStringLiteral("path"), result.planPath);
    plan.insert(QStringLiteral("name"), result.planName);
    plan.insert(QStringLiteral("action_steps"), result.totalSteps);
    plan.insert(QStringLiteral("repeat"), result.repeat);
    plan.insert(QStringLiteral("stop_on_fail"), result.stopOnFail);
    root.insert(QStringLiteral("plan"), plan);

    QJsonObject run;
    run.insert(QStringLiteral("status"), statusName(result.status));
    run.insert(QStringLiteral("state"), stateName(result.snapshot.state));
    run.insert(QStringLiteral("exit_code"), result.exitCode());
    run.insert(QStringLiteral("source"), result.source);
    run.insert(QStringLiteral("baud"), result.baudRate);
    run.insert(QStringLiteral("started_at"), isoText(result.snapshot.startedNs));
    run.insert(QStringLiteral("finished_at"), isoText(result.snapshot.finishedNs));
    run.insert(QStringLiteral("duration_ms"), static_cast<double>(result.durationMs));
    run.insert(QStringLiteral("passed"), result.snapshot.passed);
    run.insert(QStringLiteral("failed"), result.snapshot.failed);
    run.insert(QStringLiteral("skipped"), result.snapshot.skipped);
    run.insert(QStringLiteral("timed_out"), result.timedOut);
    run.insert(QStringLiteral("dropped_results"), result.snapshot.droppedResults);
    run.insert(QStringLiteral("dropped_events"), result.snapshot.droppedEvents);
    if (result.reportDir.isEmpty()) {
        run.insert(QStringLiteral("report_dir"), QJsonValue::Null);
    } else {
        run.insert(QStringLiteral("report_dir"), result.reportDir);
    }
    const QString error = result.error.isEmpty() ? QString()
                                                 : result.error;
    run.insert(QStringLiteral("error"),
               error.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(error));
    root.insert(QStringLiteral("run"), run);

    QJsonArray results;
    for (const autotest::StepResult &step : result.results) {
        QJsonObject item;
        item.insert(QStringLiteral("iteration"), step.iteration);
        item.insert(QStringLiteral("index"), step.index);
        item.insert(QStringLiteral("name"), step.name);
        item.insert(QStringLiteral("verdict"), verdictName(step.verdict));
        item.insert(QStringLiteral("passed"), step.passed());
        item.insert(QStringLiteral("attempts"), step.attempts);
        item.insert(QStringLiteral("elapsed_ms"), static_cast<double>(step.elapsedMs));
        item.insert(QStringLiteral("sent_hex"), hexText(step.sent));
        item.insert(QStringLiteral("received_hex"), hexText(step.received));
        item.insert(QStringLiteral("error"), step.error);
        item.insert(QStringLiteral("path"), step.path);
        results.append(item);
    }
    root.insert(QStringLiteral("results"), results);
    return root;
}

QByteArray junitXml(const RunResult &result)
{
    const int executed = static_cast<int>(result.results.size());
    int failures = 0;
    for (const autotest::StepResult &step : result.results) {
        if (!step.passed()) {
            ++failures;
        }
    }
    const int errors = runHasErrorCase(result) ? 1 : 0;
    const int skipped = skippedCases(result);
    const int tests = executed + errors + skipped;
    const QString time = secondsText(result.durationMs);

    QByteArray xml;
    QXmlStreamWriter writer(&xml);
    writer.setAutoFormatting(true);
    writer.writeStartDocument(QStringLiteral("1.0"));
    writer.writeStartElement(QStringLiteral("testsuites"));
    writer.writeAttribute(QStringLiteral("name"), QStringLiteral("egt-headless"));
    writer.writeAttribute(QStringLiteral("tests"), QString::number(tests));
    writer.writeAttribute(QStringLiteral("failures"), QString::number(failures));
    writer.writeAttribute(QStringLiteral("errors"), QString::number(errors));
    writer.writeAttribute(QStringLiteral("skipped"), QString::number(skipped));
    writer.writeAttribute(QStringLiteral("time"), time);

    writer.writeStartElement(QStringLiteral("testsuite"));
    writer.writeAttribute(QStringLiteral("name"),
                          result.planName.isEmpty() ? QStringLiteral("autotest")
                                                    : result.planName);
    writer.writeAttribute(QStringLiteral("tests"), QString::number(tests));
    writer.writeAttribute(QStringLiteral("failures"), QString::number(failures));
    writer.writeAttribute(QStringLiteral("errors"), QString::number(errors));
    writer.writeAttribute(QStringLiteral("skipped"), QString::number(skipped));
    writer.writeAttribute(QStringLiteral("time"), time);
    const QString stamp = isoText(result.snapshot.startedNs);
    if (!stamp.isEmpty()) {
        writer.writeAttribute(QStringLiteral("timestamp"), stamp);
    }
    writer.writeAttribute(QStringLiteral("hostname"), QStringLiteral("egt-headless"));

    for (const autotest::StepResult &step : result.results) {
        writer.writeStartElement(QStringLiteral("testcase"));
        writer.writeAttribute(QStringLiteral("classname"),
                              QStringLiteral("egt.autotest.iter%1").arg(step.iteration));
        writer.writeAttribute(QStringLiteral("name"),
                              step.name.isEmpty() ? QStringLiteral("step %1").arg(step.index + 1)
                                                  : step.name);
        writer.writeAttribute(QStringLiteral("time"), secondsText(step.elapsedMs));
        if (!step.passed()) {
            writer.writeStartElement(QStringLiteral("failure"));
            writer.writeAttribute(QStringLiteral("type"), QStringLiteral("failure"));
            writer.writeAttribute(QStringLiteral("message"),
                                  step.error.isEmpty() ? QStringLiteral("判定失败")
                                                       : step.error);
            if (!step.error.isEmpty()) {
                writer.writeCharacters(step.error);
            }
            writer.writeEndElement(); // failure
        }
        writer.writeEndElement(); // testcase
    }

    for (int index = 0; index < skipped; ++index) {
        writer.writeStartElement(QStringLiteral("testcase"));
        writer.writeAttribute(QStringLiteral("classname"), QStringLiteral("egt.autotest"));
        writer.writeAttribute(QStringLiteral("name"),
                              QStringLiteral("not-run-%1").arg(index + 1));
        writer.writeAttribute(QStringLiteral("time"), QStringLiteral("0.000"));
        writer.writeStartElement(QStringLiteral("skipped"));
        writer.writeAttribute(QStringLiteral("message"),
                              QStringLiteral("未执行：计划提前结束"));
        writer.writeEndElement(); // skipped
        writer.writeEndElement(); // testcase
    }

    if (errors > 0) {
        writer.writeStartElement(QStringLiteral("testcase"));
        writer.writeAttribute(QStringLiteral("classname"), QStringLiteral("egt.autotest.run"));
        writer.writeAttribute(QStringLiteral("name"), QStringLiteral("run"));
        writer.writeAttribute(QStringLiteral("time"), time);
        writer.writeStartElement(QStringLiteral("error"));
        writer.writeAttribute(QStringLiteral("type"), QStringLiteral("run_error"));
        writer.writeAttribute(QStringLiteral("message"),
                              result.snapshot.error.value_or(QStringLiteral("运行错误")));
        writer.writeCharacters(result.snapshot.error.value_or(QStringLiteral("运行错误")));
        writer.writeEndElement(); // error
        writer.writeEndElement(); // testcase
    }

    QString systemError;
    if (result.timedOut) {
        systemError += result.error.isEmpty()
            ? QStringLiteral("整体运行超时")
            : result.error;
    } else if (result.status == RunResult::Status::SetupError) {
        systemError = result.error;
    }
    if (!systemError.isEmpty()) {
        writer.writeStartElement(QStringLiteral("system-err"));
        writer.writeCharacters(systemError);
        writer.writeEndElement();
    }

    writer.writeEndElement(); // testsuite
    writer.writeEndElement(); // testsuites
    writer.writeEndDocument();
    return xml;
}

bool writeTextFile(const QString &path, const QByteArray &data, QString *error)
{
    if (path.isEmpty()) {
        *error = QStringLiteral("输出路径为空");
        return false;
    }
    const QFileInfo info(path);
    const QString parent = info.absolutePath();
    if (!parent.isEmpty() && !QDir().mkpath(parent)) {
        *error = QStringLiteral("无法创建输出目录：%1").arg(parent);
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        *error = QStringLiteral("无法写入 %1：%2").arg(path, file.errorString());
        return false;
    }
    if (file.write(data) != data.size()) {
        *error = QStringLiteral("写入 %1 不完整：%2").arg(path, file.errorString());
        return false;
    }
    if (!file.flush()) {
        *error = QStringLiteral("刷新 %1 失败：%2").arg(path, file.errorString());
        return false;
    }
    file.close();
    return true;
}

} // namespace egt::headless
