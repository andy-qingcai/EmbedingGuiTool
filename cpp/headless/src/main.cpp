#include "headless/src/Cli.h"
#include "headless/src/McpServer.h"
#include "headless/src/ReportFormats.h"
#include "headless/src/Runner.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QTextStream>

namespace {

QTextStream &out()
{
    static QTextStream stream(stdout);
    return stream;
}

QTextStream &err()
{
    static QTextStream stream(stderr);
    return stream;
}

void printOutcome(const egt::headless::RunResult &result)
{
    if (result.status == egt::headless::RunResult::Status::SetupError) {
        err() << QStringLiteral("设置失败：%1\n").arg(result.error);
        err().flush();
        return;
    }
    out() << QStringLiteral("计划：%1\n").arg(result.planName);
    out() << QStringLiteral("来源：%1 @ %2\n").arg(result.source).arg(result.baudRate);
    out() << QStringLiteral("状态：%1（通过 %2，失败 %3，跳过 %4，耗时 %5 ms）\n")
                 .arg(result.status == egt::headless::RunResult::Status::Passed
                          ? QStringLiteral("PASS")
                          : QStringLiteral("FAIL"))
                 .arg(result.snapshot.passed)
                 .arg(result.snapshot.failed)
                 .arg(result.snapshot.skipped)
                 .arg(result.durationMs);
    if (!result.reportDir.isEmpty()) {
        out() << QStringLiteral("报告：%1\n").arg(result.reportDir);
    }
    if (!result.error.isEmpty()) {
        err() << QStringLiteral("错误：%1\n").arg(result.error);
        err().flush();
    }
    out().flush();
}

/// Writes the optional JSON/JUnit artifacts. A write failure is a setup-level
/// failure (exit 2) because the requested deliverable does not exist.
bool writeArtifacts(const egt::headless::RunResult &result,
                    const egt::headless::Options &options)
{
    QString error;
    if (options.hasJson) {
        const QByteArray json =
            QJsonDocument(egt::headless::runJsonObject(result)).toJson(QJsonDocument::Indented);
        if (!egt::headless::writeTextFile(options.jsonPath, json, &error)) {
            err() << error << QLatin1Char('\n');
            err().flush();
            return false;
        }
    }
    if (options.hasJunit) {
        if (!egt::headless::writeTextFile(options.junitPath,
                                          egt::headless::junitXml(result), &error)) {
            err() << error << QLatin1Char('\n');
            err().flush();
            return false;
        }
    }
    return true;
}

int runCli(const QStringList &arguments)
{
    const egt::headless::Options options = egt::headless::parseArguments(arguments);
    switch (options.mode) {
    case egt::headless::Options::Mode::Help:
        out() << egt::headless::usageText();
        out().flush();
        return 0;
    case egt::headless::Options::Mode::Version:
        out() << egt::headless::versionText() << QLatin1Char('\n');
        out().flush();
        return 0;
    case egt::headless::Options::Mode::McpStdio:
        return egt::headless::runMcpStdio();
    case egt::headless::Options::Mode::Invalid:
        err() << QStringLiteral("错误：%1\n\n").arg(options.error);
        err() << egt::headless::usageText();
        err().flush();
        return 2;
    case egt::headless::Options::Mode::Run:
        break;
    }

    egt::headless::RunRequest request;
    request.planPath = options.planPath;
    request.endpoint = egt::headless::endpointFor(options);
    request.baudRate = options.baudRate;
    request.workspace = options.outputDir;
    request.timeoutMs = options.timeoutMs;

    QString planText;
    QString error;
    if (!egt::headless::readPlanFile(options.planPath, &planText, &error)) {
        egt::headless::RunResult result;
        result.status = egt::headless::RunResult::Status::SetupError;
        result.error = error;
        result.planPath = options.planPath;
        result.source = request.endpoint;
        result.baudRate = request.baudRate;
        result.workspace = request.workspace;
        printOutcome(result);
        if (!writeArtifacts(result, options)) {
            return 2;
        }
        return result.exitCode();
    }
    request.planText = planText;

    const egt::headless::RunResult result = egt::headless::executePlan(request);
    printOutcome(result);
    if (!writeArtifacts(result, options)) {
        return 2;
    }
    return result.exitCode();
}

} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("egt_headless"));
    QCoreApplication::setApplicationVersion(QStringLiteral(EGT_HEADLESS_VERSION));
    return runCli(app.arguments());
}
