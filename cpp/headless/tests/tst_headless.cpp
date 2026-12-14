#include "headless/src/Cli.h"
#include "headless/src/ReportFormats.h"
#include "headless/src/Runner.h"

#include <QtTest>

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QXmlStreamReader>

#include <algorithm>

using namespace egt::headless;
namespace autotest = egt::autotest;
using egt::autotest::RunState;
using egt::autotest::StepResult;
using egt::autotest::Verdict;

namespace {

const QString kBinary = QStringLiteral(EGT_HEADLESS_BINARY);
const QString kFixtures = QStringLiteral(EGT_HEADLESS_FIXTURES);

struct ProcessResult {
    bool started = false;
    bool finished = false;
    int exitCode = -1;
    QByteArray out;
    QByteArray err;
    qint64 elapsedMs = 0;
};

ProcessResult runProcess(const QStringList &arguments,
                         const QByteArray &stdinBytes = QByteArray(),
                         int timeoutMs = 30000)
{
    ProcessResult result;
    QProcess process;
    process.setProgram(kBinary);
    process.setArguments(arguments);
    QElapsedTimer timer;
    timer.start();
    process.start();
    result.started = process.waitForStarted(5000);
    if (!result.started) {
        result.err = process.errorString().toUtf8();
        return result;
    }
    if (!stdinBytes.isEmpty()) {
        process.write(stdinBytes);
    }
    process.closeWriteChannel();
    result.finished = process.waitForFinished(timeoutMs);
    if (!result.finished) {
        process.kill();
        process.waitForFinished(2000);
    }
    result.exitCode =
        process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1;
    result.out = process.readAllStandardOutput();
    result.err = process.readAllStandardError();
    result.elapsedMs = timer.elapsed();
    return result;
}

QString fixture(const QString &name)
{
    return QDir(kFixtures).filePath(name);
}

QJsonObject readJsonObject(const QString &path, QString *error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        *error = QStringLiteral("cannot read %1").arg(path);
        return {};
    }
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (document.isNull() || !document.isObject()) {
        *error = QStringLiteral("invalid JSON in %1: %2").arg(path, parseError.errorString());
        return {};
    }
    return document.object();
}

QList<QJsonObject> parseJsonLines(const QByteArray &text, QString *error)
{
    QList<QJsonObject> messages;
    const QList<QByteArray> lines = text.split('\n');
    for (const QByteArray &raw : lines) {
        const QByteArray line = raw.trimmed();
        if (line.isEmpty()) {
            continue;
        }
        QJsonParseError parseError{};
        const QJsonDocument document = QJsonDocument::fromJson(line, &parseError);
        if (document.isNull() || !document.isObject()) {
            *error = QStringLiteral("stdout line is not a JSON object: %1 (%2)")
                         .arg(QString::fromUtf8(line.left(120)), parseError.errorString());
            return {};
        }
        messages.append(document.object());
    }
    return messages;
}

QJsonObject messageById(const QList<QJsonObject> &messages, int id)
{
    for (const QJsonObject &message : messages) {
        if (message.value(QStringLiteral("id")).toInt(-1) == id) {
            return message;
        }
    }
    return {};
}

QString textOfResult(const QJsonObject &message)
{
    const QJsonArray content =
        message.value(QStringLiteral("result")).toObject().value(QStringLiteral("content"))
            .toArray();
    if (content.isEmpty()) {
        return {};
    }
    return content.at(0).toObject().value(QStringLiteral("text")).toString();
}

bool resultIsError(const QJsonObject &message)
{
    return message.value(QStringLiteral("result"))
        .toObject()
        .value(QStringLiteral("isError"))
        .toBool(true);
}

struct JunitFacts {
    bool ok = false;
    QString rootName;
    int tests = -1;
    int failures = -1;
    int errors = -1;
    int skipped = -1;
    int cases = 0;
    int failureElements = 0;
    int errorElements = 0;
    int skippedElements = 0;
    bool hasSystemErr = false;
};

JunitFacts readJunit(const QByteArray &xml)
{
    JunitFacts facts;
    QXmlStreamReader reader(xml);
    while (!reader.atEnd()) {
        reader.readNext();
        if (reader.isStartElement()) {
            const QString name = reader.name().toString();
            if (name == QLatin1String("testsuites")) {
                facts.rootName = reader.attributes().value(QStringLiteral("name")).toString();
                facts.tests = reader.attributes().value(QStringLiteral("tests")).toInt();
                facts.failures = reader.attributes().value(QStringLiteral("failures")).toInt();
                facts.errors = reader.attributes().value(QStringLiteral("errors")).toInt();
                facts.skipped = reader.attributes().value(QStringLiteral("skipped")).toInt();
            } else if (name == QLatin1String("testcase")) {
                ++facts.cases;
            } else if (name == QLatin1String("failure")) {
                ++facts.failureElements;
            } else if (name == QLatin1String("error")) {
                ++facts.errorElements;
            } else if (name == QLatin1String("skipped")) {
                ++facts.skippedElements;
            } else if (name == QLatin1String("system-err")) {
                facts.hasSystemErr = true;
            }
        }
    }
    facts.ok = !reader.hasError();
    return facts;
}

QByteArray jsonLine(const QJsonObject &object)
{
    return QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
}

QJsonObject toolsCallRequest(int id, const QString &tool, const QJsonObject &arguments)
{
    QJsonObject params;
    params.insert(QStringLiteral("name"), tool);
    params.insert(QStringLiteral("arguments"), arguments);
    QJsonObject request;
    request.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
    request.insert(QStringLiteral("id"), id);
    request.insert(QStringLiteral("method"), QStringLiteral("tools/call"));
    request.insert(QStringLiteral("params"), params);
    return request;
}

autotest::StepResult makeStep(int index, const QString &name, autotest::Verdict verdict,
                              const QByteArray &sent, const QByteArray &received,
                              const QString &error, const QString &path)
{
    autotest::StepResult step;
    step.iteration = 1;
    step.index = index;
    step.name = name;
    step.verdict = verdict;
    step.attempts = 1;
    step.elapsedMs = 5;
    step.sent = sent;
    step.received = received;
    step.error = error;
    step.path = path;
    return step;
}

} // namespace

class TestHeadless : public QObject {
    Q_OBJECT
private slots:
    void parseArgumentsDefaults();
    void parseArgumentsRejectsBadUsage();

    void cliHelpAndVersion();
    void cliBadUsageExitsTwo();
    void cliPassingPlanWritesReports();
    void cliFailingPlanExitsOne();
    void cliInvalidPlanExitsTwo();
    void cliMissingPlanFileExitsTwo();
    void cliUnopenablePortExitsTwo();
    void cliTimeoutStopsBounded();

    void mcpInitializeAndToolsList();
    void mcpRunAutotestCall();
    void mcpErrorsAndEof();

    void reportFormatsUnit();
};

void TestHeadless::parseArgumentsDefaults()
{
    const Options options =
        parseArguments({QStringLiteral("egt_headless"), QStringLiteral("--plan"),
                        QStringLiteral("plan.json"), QStringLiteral("--source"),
                        QStringLiteral("sim://echo")});
    QCOMPARE(int(options.mode), int(Options::Mode::Run));
    QCOMPARE(options.planPath, QStringLiteral("plan.json"));
    QCOMPARE(options.sourceEndpoint, QStringLiteral("sim://echo"));
    QCOMPARE(endpointFor(options), QStringLiteral("sim://echo"));
    QCOMPARE(options.baudRate, 115200);
    QCOMPARE(options.timeoutMs, kDefaultTimeoutMs);
    QCOMPARE(options.outputDir, QDir::currentPath());
    QVERIFY(!options.hasJson);
    QVERIFY(!options.hasJunit);

    const Options portOptions =
        parseArguments({QStringLiteral("egt_headless"), QStringLiteral("--plan"),
                        QStringLiteral("p.json"), QStringLiteral("--port"),
                        QStringLiteral("/dev/cu.fake"), QStringLiteral("--baud"),
                        QStringLiteral("9600"), QStringLiteral("--timeout-ms"),
                        QStringLiteral("5000")});
    QCOMPARE(int(portOptions.mode), int(Options::Mode::Run));
    QCOMPARE(endpointFor(portOptions), QStringLiteral("/dev/cu.fake"));
    QCOMPARE(portOptions.baudRate, 9600);
    QCOMPARE(portOptions.timeoutMs, 5000);
}

void TestHeadless::parseArgumentsRejectsBadUsage()
{
    const QList<QStringList> bad = {
        {QStringLiteral("egt_headless")},
        {QStringLiteral("egt_headless"), QStringLiteral("--plan"), QStringLiteral("p.json")},
        {QStringLiteral("egt_headless"), QStringLiteral("--plan"), QStringLiteral("p.json"),
         QStringLiteral("--source"), QStringLiteral("sim://echo"), QStringLiteral("--port"),
         QStringLiteral("/dev/cu.fake")},
        {QStringLiteral("egt_headless"), QStringLiteral("--plan"), QStringLiteral("p.json"),
         QStringLiteral("--source"), QStringLiteral("/dev/cu.fake")},
        {QStringLiteral("egt_headless"), QStringLiteral("--mcp"), QStringLiteral("http")},
        {QStringLiteral("egt_headless"), QStringLiteral("--mcp"), QStringLiteral("stdio"),
         QStringLiteral("--plan"), QStringLiteral("p.json")},
        {QStringLiteral("egt_headless"), QStringLiteral("--bogus")},
        {QStringLiteral("egt_headless"), QStringLiteral("--plan")},
        {QStringLiteral("egt_headless"), QStringLiteral("--plan"), QStringLiteral("p.json"),
         QStringLiteral("--source"), QStringLiteral("sim://echo"), QStringLiteral("--timeout-ms"),
         QStringLiteral("0")},
        {QStringLiteral("egt_headless"), QStringLiteral("--plan"), QStringLiteral("p.json"),
         QStringLiteral("--source"), QStringLiteral("sim://echo"), QStringLiteral("extra")},
    };
    for (const QStringList &arguments : bad) {
        const Options options = parseArguments(arguments);
        QVERIFY2(options.mode == Options::Mode::Invalid,
                 qPrintable(arguments.join(QLatin1Char(' '))));
        QVERIFY2(!options.error.isEmpty(),
                 qPrintable(arguments.join(QLatin1Char(' '))));
    }

    const Options mcp = parseArguments({QStringLiteral("egt_headless"), QStringLiteral("--mcp"),
                                        QStringLiteral("stdio")});
    QCOMPARE(int(mcp.mode), int(Options::Mode::McpStdio));
}

void TestHeadless::cliHelpAndVersion()
{
    {
        const ProcessResult process = runProcess({QStringLiteral("--help")});
        QVERIFY(process.started);
        QVERIFY(process.finished);
        QCOMPARE(process.exitCode, 0);
        const QString text = QString::fromUtf8(process.out);
        QVERIFY(text.contains(QStringLiteral("用法")));
        QVERIFY(text.contains(QStringLiteral("--plan")));
        QVERIFY(text.contains(QStringLiteral("--mcp stdio")));
    }
    {
        const ProcessResult process = runProcess({QStringLiteral("--version")});
        QVERIFY(process.finished);
        QCOMPARE(process.exitCode, 0);
        QVERIFY(QString::fromUtf8(process.out).contains(QStringLiteral("egt_headless")));
    }
}

void TestHeadless::cliBadUsageExitsTwo()
{
    {
        const ProcessResult process = runProcess({});
        QVERIFY(process.finished);
        QCOMPARE(process.exitCode, 2);
        QVERIFY(QString::fromUtf8(process.err).contains(QStringLiteral("用法")));
    }
    {
        const ProcessResult process =
            runProcess({QStringLiteral("--plan"), fixture(QStringLiteral("echo_pass.json"))});
        QVERIFY(process.finished);
        QCOMPARE(process.exitCode, 2);
        QVERIFY(QString::fromUtf8(process.err).contains(QStringLiteral("--source")));
    }
    {
        const ProcessResult process =
            runProcess({QStringLiteral("--plan"), fixture(QStringLiteral("echo_pass.json")),
                        QStringLiteral("--source"), QStringLiteral("/dev/cu.not-a-real-port")});
        QVERIFY(process.finished);
        QCOMPARE(process.exitCode, 2);
        QVERIFY(QString::fromUtf8(process.err).contains(QStringLiteral("sim://")));
    }
}

void TestHeadless::cliPassingPlanWritesReports()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString jsonPath = temp.filePath(QStringLiteral("run.json"));
    const QString junitPath = temp.filePath(QStringLiteral("junit.xml"));

    const ProcessResult process =
        runProcess({QStringLiteral("--plan"), fixture(QStringLiteral("echo_pass.json")),
                    QStringLiteral("--source"), QStringLiteral("sim://echo"),
                    QStringLiteral("--out"), temp.path(), QStringLiteral("--json"), jsonPath,
                    QStringLiteral("--junit"), junitPath, QStringLiteral("--timeout-ms"),
                    QStringLiteral("20000")});
    QVERIFY2(process.finished,
             qPrintable(QStringLiteral("stderr=%1").arg(QString::fromUtf8(process.err))));
    QVERIFY2(process.exitCode == 0,
             qPrintable(QStringLiteral("exit=%1 stderr=%2")
                            .arg(process.exitCode)
                            .arg(QString::fromUtf8(process.err))));

    QString error;
    const QJsonObject root = readJsonObject(jsonPath, &error);
    QVERIFY2(!root.isEmpty(), qPrintable(error));
    QCOMPARE(root.value(QStringLiteral("schema")).toString(),
             QStringLiteral("egt-headless/run/v1"));
    const QJsonObject plan = root.value(QStringLiteral("plan")).toObject();
    QCOMPARE(plan.value(QStringLiteral("name")).toString(),
             QStringLiteral("headless echo pass"));
    QCOMPARE(plan.value(QStringLiteral("action_steps")).toInt(), 2);
    const QJsonObject run = root.value(QStringLiteral("run")).toObject();
    QCOMPARE(run.value(QStringLiteral("status")).toString(), QStringLiteral("passed"));
    QCOMPARE(run.value(QStringLiteral("state")).toString(), QStringLiteral("finished"));
    QCOMPARE(run.value(QStringLiteral("exit_code")).toInt(), 0);
    QCOMPARE(run.value(QStringLiteral("source")).toString(), QStringLiteral("sim://echo"));
    QCOMPARE(run.value(QStringLiteral("passed")).toInt(), 2);
    QCOMPARE(run.value(QStringLiteral("failed")).toInt(), 0);
    QCOMPARE(run.value(QStringLiteral("skipped")).toInt(), 0);
    QVERIFY(!run.value(QStringLiteral("timed_out")).toBool(true));
    QVERIFY(!run.value(QStringLiteral("started_at")).toString().isEmpty());
    const QJsonArray results = root.value(QStringLiteral("results")).toArray();
    QCOMPARE(results.size(), 2);
    for (const QJsonValue &value : results) {
        const QJsonObject item = value.toObject();
        QCOMPARE(item.value(QStringLiteral("verdict")).toString(), QStringLiteral("PASS"));
        QVERIFY(item.value(QStringLiteral("passed")).toBool());
    }
    QCOMPARE(results.at(0).toObject().value(QStringLiteral("sent_hex")).toString(),
             QStringLiteral("70 69 6E 67 0A"));
    QCOMPARE(results.at(1).toObject().value(QStringLiteral("sent_hex")).toString(),
             QStringLiteral("01 02 03"));

    const QString reportDir = run.value(QStringLiteral("report_dir")).toString();
    QVERIFY(!reportDir.isEmpty());
    for (const QString &name :
         {QStringLiteral("report.csv"), QStringLiteral("transcript.log"),
          QStringLiteral("plan.json"), QStringLiteral("summary.txt")}) {
        QVERIFY2(QFileInfo(QDir(reportDir).filePath(name)).exists(), qPrintable(name));
    }
    QFile summary(QDir(reportDir).filePath(QStringLiteral("summary.txt")));
    QVERIFY(summary.open(QIODevice::ReadOnly));
    const QString summaryText = QString::fromUtf8(summary.readAll());
    QVERIFY(summaryText.contains(QStringLiteral("PASS")));
    QVERIFY(summaryText.contains(QStringLiteral("通过：2")));

    QFile junitFile(junitPath);
    QVERIFY(junitFile.open(QIODevice::ReadOnly));
    const JunitFacts facts = readJunit(junitFile.readAll());
    QVERIFY(facts.ok);
    QCOMPARE(facts.rootName, QStringLiteral("egt-headless"));
    QCOMPARE(facts.tests, 2);
    QCOMPARE(facts.failures, 0);
    QCOMPARE(facts.errors, 0);
    QCOMPARE(facts.skipped, 0);
    QCOMPARE(facts.cases, 2);
    QCOMPARE(facts.failureElements, 0);

    QVERIFY(QString::fromUtf8(process.out).contains(QStringLiteral("PASS")));
}

void TestHeadless::cliFailingPlanExitsOne()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString jsonPath = temp.filePath(QStringLiteral("run.json"));
    const QString junitPath = temp.filePath(QStringLiteral("junit.xml"));

    const ProcessResult process =
        runProcess({QStringLiteral("--plan"), fixture(QStringLiteral("echo_fail.json")),
                    QStringLiteral("--source"), QStringLiteral("sim://echo"),
                    QStringLiteral("--out"), temp.path(), QStringLiteral("--json"), jsonPath,
                    QStringLiteral("--junit"), junitPath, QStringLiteral("--timeout-ms"),
                    QStringLiteral("20000")});
    QVERIFY(process.finished);
    QCOMPARE(process.exitCode, 1);

    QString error;
    const QJsonObject root = readJsonObject(jsonPath, &error);
    QVERIFY2(!root.isEmpty(), qPrintable(error));
    const QJsonObject run = root.value(QStringLiteral("run")).toObject();
    QCOMPARE(run.value(QStringLiteral("status")).toString(), QStringLiteral("failed"));
    QCOMPARE(run.value(QStringLiteral("state")).toString(), QStringLiteral("finished"));
    QCOMPARE(run.value(QStringLiteral("exit_code")).toInt(), 1);
    QCOMPARE(run.value(QStringLiteral("passed")).toInt(), 0);
    QCOMPARE(run.value(QStringLiteral("failed")).toInt(), 1);
    QVERIFY(run.value(QStringLiteral("error")).isNull());
    const QJsonArray results = root.value(QStringLiteral("results")).toArray();
    QCOMPARE(results.size(), 1);
    QCOMPARE(results.at(0).toObject().value(QStringLiteral("verdict")).toString(),
             QStringLiteral("FAIL"));
    QVERIFY(results.at(0).toObject().value(QStringLiteral("error")).toString().contains(
        QStringLiteral("超时")));

    QFile junitFile(junitPath);
    QVERIFY(junitFile.open(QIODevice::ReadOnly));
    const JunitFacts facts = readJunit(junitFile.readAll());
    QVERIFY(facts.ok);
    QCOMPARE(facts.tests, 1);
    QCOMPARE(facts.failures, 1);
    QCOMPARE(facts.failureElements, 1);
    QCOMPARE(facts.cases, 1);
}

void TestHeadless::cliInvalidPlanExitsTwo()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString jsonPath = temp.filePath(QStringLiteral("run.json"));

    const ProcessResult process =
        runProcess({QStringLiteral("--plan"), fixture(QStringLiteral("invalid_plan.json")),
                    QStringLiteral("--source"), QStringLiteral("sim://echo"),
                    QStringLiteral("--out"), temp.path(), QStringLiteral("--json"), jsonPath});
    QVERIFY(process.finished);
    QCOMPARE(process.exitCode, 2);
    QVERIFY(QString::fromUtf8(process.err).contains(QStringLiteral("计划无效")));

    QString error;
    const QJsonObject root = readJsonObject(jsonPath, &error);
    QVERIFY2(!root.isEmpty(), qPrintable(error));
    const QJsonObject run = root.value(QStringLiteral("run")).toObject();
    QCOMPARE(run.value(QStringLiteral("status")).toString(), QStringLiteral("setup_error"));
    QCOMPARE(run.value(QStringLiteral("exit_code")).toInt(), 2);
    QCOMPARE(run.value(QStringLiteral("state")).toString(), QStringLiteral("idle"));
    QCOMPARE(root.value(QStringLiteral("results")).toArray().size(), 0);
}

void TestHeadless::cliMissingPlanFileExitsTwo()
{
    const ProcessResult process =
        runProcess({QStringLiteral("--plan"), fixture(QStringLiteral("no_such_plan.json")),
                    QStringLiteral("--source"), QStringLiteral("sim://echo")});
    QVERIFY(process.finished);
    QCOMPARE(process.exitCode, 2);
    QVERIFY(QString::fromUtf8(process.err).contains(QStringLiteral("不存在")));
}

void TestHeadless::cliUnopenablePortExitsTwo()
{
    // A path that cannot be a serial device: the run must stop at setup and
    // report exit 2 instead of running the plan or waiting forever.
    const QString endpoint =
        QDir(QDir::tempPath()).filePath(QStringLiteral("egt-headless-no-such-port"));
    const ProcessResult process =
        runProcess({QStringLiteral("--plan"), fixture(QStringLiteral("echo_pass.json")),
                    QStringLiteral("--port"), endpoint, QStringLiteral("--timeout-ms"),
                    QStringLiteral("20000")},
                   QByteArray(), 30000);
    QVERIFY2(process.finished, "opening a nonexistent port must be bounded");
    QCOMPARE(process.exitCode, 2);
    QVERIFY(QString::fromUtf8(process.err).contains(QStringLiteral("打开来源失败")));
}

void TestHeadless::cliTimeoutStopsBounded()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString jsonPath = temp.filePath(QStringLiteral("run.json"));

    const ProcessResult process =
        runProcess({QStringLiteral("--plan"), fixture(QStringLiteral("echo_slow.json")),
                    QStringLiteral("--source"), QStringLiteral("sim://echo"),
                    QStringLiteral("--out"), temp.path(), QStringLiteral("--json"), jsonPath,
                    QStringLiteral("--timeout-ms"), QStringLiteral("300")},
                    QByteArray(), 20000);
    QVERIFY2(process.finished, "the CLI must stop a run at --timeout-ms");
    QCOMPARE(process.exitCode, 1);
    QVERIFY2(process.elapsedMs < 15000,
             qPrintable(QStringLiteral("elapsed=%1 ms").arg(process.elapsedMs)));

    QString error;
    const QJsonObject root = readJsonObject(jsonPath, &error);
    QVERIFY2(!root.isEmpty(), qPrintable(error));
    const QJsonObject run = root.value(QStringLiteral("run")).toObject();
    QCOMPARE(run.value(QStringLiteral("status")).toString(), QStringLiteral("failed"));
    QCOMPARE(run.value(QStringLiteral("state")).toString(), QStringLiteral("stopped"));
    QVERIFY(run.value(QStringLiteral("timed_out")).toBool());
    QVERIFY(run.value(QStringLiteral("error")).toString().contains(QStringLiteral("超过")));
}

void TestHeadless::mcpInitializeAndToolsList()
{
    QByteArray input;
    input += jsonLine(QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                                  {QStringLiteral("id"), 1},
                                  {QStringLiteral("method"), QStringLiteral("initialize")},
                                  {QStringLiteral("params"), QJsonObject{}}});
    input += jsonLine(QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                                  {QStringLiteral("method"),
                                   QStringLiteral("notifications/initialized")}});
    input += jsonLine(QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                                  {QStringLiteral("id"), 2},
                                  {QStringLiteral("method"), QStringLiteral("tools/list")}});

    const ProcessResult process =
        runProcess({QStringLiteral("--mcp"), QStringLiteral("stdio")}, input);
    QVERIFY2(process.finished,
             qPrintable(QStringLiteral("stderr=%1").arg(QString::fromUtf8(process.err))));
    QCOMPARE(process.exitCode, 0);

    QString error;
    const QList<QJsonObject> messages = parseJsonLines(process.out, &error);
    QVERIFY2(!messages.isEmpty(), qPrintable(error));
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(messages.size(), 2);

    const QJsonObject initialize = messageById(messages, 1);
    QVERIFY(!initialize.isEmpty());
    const QJsonObject initResult = initialize.value(QStringLiteral("result")).toObject();
    QCOMPARE(initResult.value(QStringLiteral("protocolVersion")).toString(),
             QStringLiteral("2024-11-05"));
    const QJsonObject serverInfo = initResult.value(QStringLiteral("serverInfo")).toObject();
    QCOMPARE(serverInfo.value(QStringLiteral("name")).toString(),
             QStringLiteral("egt_headless"));
    QVERIFY(!serverInfo.value(QStringLiteral("version")).toString().isEmpty());
    QVERIFY(initResult.value(QStringLiteral("capabilities"))
                .toObject()
                .contains(QStringLiteral("tools")));

    const QJsonObject list = messageById(messages, 2);
    QVERIFY(!list.isEmpty());
    const QJsonArray tools = list.value(QStringLiteral("result"))
                                 .toObject()
                                 .value(QStringLiteral("tools"))
                                 .toArray();
    QStringList names;
    for (const QJsonValue &value : tools) {
        names.append(value.toObject().value(QStringLiteral("name")).toString());
    }
    std::sort(names.begin(), names.end());
    const QStringList expectedNames = {QStringLiteral("list_plans"),
                                       QStringLiteral("run_autotest"),
                                       QStringLiteral("version")};
    QCOMPARE(names, expectedNames);

    QJsonObject runTool;
    for (const QJsonValue &value : tools) {
        if (value.toObject().value(QStringLiteral("name")).toString()
            == QLatin1String("run_autotest")) {
            runTool = value.toObject();
        }
    }
    QVERIFY(!runTool.isEmpty());
    const QJsonArray required = runTool.value(QStringLiteral("inputSchema"))
                                    .toObject()
                                    .value(QStringLiteral("required"))
                                    .toArray();
    QCOMPARE(required.size(), 1);
    QCOMPARE(required.at(0).toString(), QStringLiteral("plan"));
}

void TestHeadless::mcpRunAutotestCall()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());

    QJsonObject arguments;
    arguments.insert(QStringLiteral("plan"), fixture(QStringLiteral("echo_pass.json")));
    arguments.insert(QStringLiteral("source"), QStringLiteral("sim://echo"));
    arguments.insert(QStringLiteral("outputDir"), temp.path());
    arguments.insert(QStringLiteral("timeoutMs"), 20000);
    const QByteArray input = jsonLine(toolsCallRequest(3, QStringLiteral("run_autotest"),
                                                       arguments));

    const ProcessResult process =
        runProcess({QStringLiteral("--mcp"), QStringLiteral("stdio")}, input);
    QVERIFY2(process.finished,
             qPrintable(QStringLiteral("stderr=%1").arg(QString::fromUtf8(process.err))));
    QCOMPARE(process.exitCode, 0);

    QString error;
    const QList<QJsonObject> messages = parseJsonLines(process.out, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(messages.size(), 1);
    const QJsonObject response = messageById(messages, 3);
    QVERIFY(!response.isEmpty());
    QVERIFY(!resultIsError(response));
    const QString text = textOfResult(response);
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8(), &parseError);
    QVERIFY2(document.isObject(), qPrintable(parseError.errorString()));
    const QJsonObject summary = document.object();
    const QJsonObject run = summary.value(QStringLiteral("run")).toObject();
    QCOMPARE(run.value(QStringLiteral("status")).toString(), QStringLiteral("passed"));
    QCOMPARE(run.value(QStringLiteral("passed")).toInt(), 2);
    QCOMPARE(run.value(QStringLiteral("failed")).toInt(), 0);
    QVERIFY(QFileInfo(run.value(QStringLiteral("report_dir")).toString()).isDir());
    QCOMPARE(summary.value(QStringLiteral("results")).toArray().size(), 2);
}

void TestHeadless::mcpErrorsAndEof()
{
    QByteArray input;
    input += "{not json\n";
    input += jsonLine(QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                                  {QStringLiteral("id"), 10},
                                  {QStringLiteral("method"), QStringLiteral("no/such")}});
    input += jsonLine(toolsCallRequest(11, QStringLiteral("no_such_tool"), QJsonObject{}));
    input += jsonLine(toolsCallRequest(
        12, QStringLiteral("run_autotest"),
        QJsonObject{{QStringLiteral("plan"), fixture(QStringLiteral("echo_pass.json"))},
                    {QStringLiteral("source"), QStringLiteral("/dev/cu.not-a-real-port")}}));
    input += jsonLine(toolsCallRequest(13, QStringLiteral("run_autotest"), QJsonObject{}));

    const ProcessResult process =
        runProcess({QStringLiteral("--mcp"), QStringLiteral("stdio")}, input);
    QVERIFY(process.finished);
    QCOMPARE(process.exitCode, 0);

    QString error;
    const QList<QJsonObject> messages = parseJsonLines(process.out, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(messages.size(), 5);

    QVERIFY(messages.at(0).value(QStringLiteral("id")).isNull());
    QCOMPARE(messages.at(0)
                 .value(QStringLiteral("error"))
                 .toObject()
                 .value(QStringLiteral("code"))
                 .toInt(),
             -32700);
    QCOMPARE(messages.at(1)
                 .value(QStringLiteral("error"))
                 .toObject()
                 .value(QStringLiteral("code"))
                 .toInt(),
             -32601);
    QCOMPARE(messages.at(2)
                 .value(QStringLiteral("error"))
                 .toObject()
                 .value(QStringLiteral("code"))
                 .toInt(),
             -32602);

    const QJsonObject rejected = messageById(messages, 12);
    QVERIFY(!rejected.isEmpty());
    QVERIFY(resultIsError(rejected));
    QVERIFY(textOfResult(rejected).contains(QStringLiteral("sim://")));

    const QJsonObject missingPlan = messageById(messages, 13);
    QVERIFY(!missingPlan.isEmpty());
    QVERIFY(resultIsError(missingPlan));
    QVERIFY(textOfResult(missingPlan).contains(QStringLiteral("plan")));

    const ProcessResult eof = runProcess({QStringLiteral("--mcp"), QStringLiteral("stdio")});
    QVERIFY(eof.finished);
    QCOMPARE(eof.exitCode, 0);
}

void TestHeadless::reportFormatsUnit()
{
    RunResult result;
    result.status = RunResult::Status::Failed;
    result.error = QStringLiteral("boom");
    result.planPath = QStringLiteral("/tmp/plan.json");
    result.planName = QStringLiteral("unit plan");
    result.totalSteps = 2;
    result.repeat = 1;
    result.stopOnFail = true;
    result.source = QStringLiteral("sim://echo");
    result.baudRate = 9600;
    result.workspace = QStringLiteral("/tmp/work");
    result.durationMs = 1234;
    result.reportDir = QStringLiteral("/tmp/work/sessions/autotest_1");
    result.snapshot.state = autotest::RunState::Error;
    result.snapshot.error = QStringLiteral("boom");
    result.snapshot.passed = 1;
    result.snapshot.failed = 1;
    result.snapshot.skipped = 1;
    result.snapshot.startedNs = QDateTime::currentMSecsSinceEpoch() * 1000000LL;
    result.snapshot.finishedNs = result.snapshot.startedNs + 1234000000LL;
    result.results = {
        makeStep(0, QStringLiteral("ok"), autotest::Verdict::Pass, QByteArray("AT\r"),
                 QByteArray("OK"), QString(), QStringLiteral("1")),
        makeStep(1, QStringLiteral("bad <name> & \"quote\""), autotest::Verdict::Fail,
                 QByteArray::fromHex("0102"), QByteArray(), QStringLiteral("nope"),
                 QStringLiteral("2")),
    };

    const QJsonObject json = runJsonObject(result);
    QCOMPARE(json.value(QStringLiteral("schema")).toString(),
             QStringLiteral("egt-headless/run/v1"));
    QCOMPARE(json.value(QStringLiteral("tool"))
                 .toObject()
                 .value(QStringLiteral("name"))
                 .toString(),
             QStringLiteral("egt_headless"));
    QCOMPARE(json.value(QStringLiteral("run"))
                 .toObject()
                 .value(QStringLiteral("status"))
                 .toString(),
             QStringLiteral("failed"));
    QCOMPARE(json.value(QStringLiteral("run"))
                 .toObject()
                 .value(QStringLiteral("state"))
                 .toString(),
             QStringLiteral("error"));
    QCOMPARE(json.value(QStringLiteral("run"))
                 .toObject()
                 .value(QStringLiteral("exit_code"))
                 .toInt(),
             1);
    const QJsonArray results = json.value(QStringLiteral("results")).toArray();
    QCOMPARE(results.size(), 2);
    QCOMPARE(results.at(0).toObject().value(QStringLiteral("sent_hex")).toString(),
             QStringLiteral("41 54 0D"));
    QCOMPARE(results.at(0).toObject().value(QStringLiteral("received_hex")).toString(),
             QStringLiteral("4F 4B"));
    QCOMPARE(results.at(0).toObject().value(QStringLiteral("elapsed_ms")).toDouble(), 5.0);

    const JunitFacts facts = readJunit(junitXml(result));
    QVERIFY(facts.ok);
    QCOMPARE(facts.tests, 4); // two executed + one error case + one skipped
    QCOMPARE(facts.failures, 1);
    QCOMPARE(facts.errors, 1);
    QCOMPARE(facts.skipped, 1);
    QCOMPARE(facts.cases, 4);
    QCOMPARE(facts.failureElements, 1);
    QCOMPARE(facts.errorElements, 1);
    QCOMPARE(facts.skippedElements, 1);

    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString path = temp.filePath(QStringLiteral("nested/dir/out.txt"));
    QString error;
    QVERIFY2(writeTextFile(path, QByteArray("hello"), &error), qPrintable(error));
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArray("hello"));
}

QTEST_GUILESS_MAIN(TestHeadless)

#include "tst_headless.moc"
