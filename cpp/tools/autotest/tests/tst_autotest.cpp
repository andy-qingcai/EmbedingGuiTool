#include "core/RawSource.h"
#include "platform/ServiceRegistry.h"
#include "platform/ToolModule.h"
#include "tools/autotest/application/Facade.h"
#include "tools/autotest/application/Runtime.h"
#include "tools/autotest/application/Service.h"
#include "tools/autotest/domain/Errors.h"
#include "tools/autotest/domain/Hex.h"
#include "tools/autotest/domain/Matching.h"
#include "tools/autotest/domain/Plan.h"
#include "tools/autotest/domain/Report.h"
#include "tools/autotest/domain/Variables.h"
#include "tools/autotest/infrastructure/ReportWriter.h"
#include "tools/autotest/infrastructure/SerialSourceAdapter.h"
#include "tools/autotest/module.h"
#include "tools/autotest/presentation/FlowEditor.h"
#include "tools/autotest/presentation/OpenSerialDialog.h"
#include "tools/autotest/presentation/Pane.h"
#include "tools/serial/application/SerialService.h"

#include <QtTest>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QThread>
#include <QTreeWidget>

#include <algorithm>
#include <memory>
#include <thread>

using namespace egt::autotest;

namespace {

QString textOf(const std::exception &error)
{
    return QString::fromUtf8(error.what());
}

// ---------------------------------------------------------------- fake source

class FakeRawSource final : public egt::IRawSource {
public:
    QList<egt::SourceSessionInfo> sessionList;
    QList<egt::IRawSourceListener *> listeners;
    std::function<void(const QByteArray &)> onSend;
    QList<QByteArray> sent;
    int openCount = 0;
    int closeCount = 0;
    int subscribeCount = 0;
    int unsubscribeCount = 0;
    QString lastEndpoint;

    void addSession(const QString &id, const QString &endpoint, bool open)
    {
        egt::SourceSessionInfo info;
        info.id = id;
        info.endpoint = endpoint;
        info.state = open ? egt::SourceState::Open : egt::SourceState::Opening;
        sessionList.append(info);
    }

    QList<egt::SourceSessionInfo> sourceSessions() const override { return sessionList; }

    QString openSession(const egt::SourceOpenRequest &request, QString *error) override
    {
        Q_UNUSED(error);
        ++openCount;
        lastEndpoint = request.endpoint;
        egt::SourceSessionInfo info;
        info.id = QStringLiteral("owned");
        info.endpoint = request.endpoint;
        info.state = egt::SourceState::Open;
        info.capturing = request.capture;
        sessionList.append(info);
        return info.id;
    }

    void closeSession(const QString &sessionId) override
    {
        ++closeCount;
        for (int i = sessionList.size() - 1; i >= 0; --i) {
            if (sessionList.at(i).id == sessionId) {
                sessionList.removeAt(i);
            }
        }
    }

    qint64 send(const QString &sessionId, const QByteArray &bytes, QString *error) override
    {
        Q_UNUSED(sessionId);
        Q_UNUSED(error);
        sent.append(bytes);
        if (onSend) {
            onSend(bytes);
        }
        return bytes.size();
    }

    bool isEndpointBusy(const QString &endpoint) const override
    {
        Q_UNUSED(endpoint);
        return false;
    }

    void subscribe(egt::IRawSourceListener *listener) override
    {
        ++subscribeCount;
        if (!listeners.contains(listener)) {
            listeners.append(listener);
        }
    }

    void unsubscribe(egt::IRawSourceListener *listener) override
    {
        ++unsubscribeCount;
        listeners.removeAll(listener);
    }

    void shutdown() override {}

    void emitChunk(const QByteArray &bytes, const QString &sessionId = QStringLiteral("s1"))
    {
        egt::RawChunk chunk;
        chunk.sessionId = sessionId;
        chunk.bytes = bytes;
        chunk.monotonicNs = 1;
        const QList<egt::IRawSourceListener *> copy = listeners;
        for (egt::IRawSourceListener *listener : copy) {
            listener->onRawChunk(chunk);
        }
    }
};

// ---------------------------------------------------------------- fake report

struct ReportState {
    QString directory = QStringLiteral("fake-report");
    QList<StepResult> results;
    QList<TranscriptEntry> entries;
    RunSummary summary;
    QString aborted;
    bool begun = false;
    bool failBegin = false;
};

class FakeReport final : public ReportPort {
public:
    explicit FakeReport(std::shared_ptr<ReportState> state) : m_state(std::move(state)) {}

    QString directory() const override { return m_state->directory; }

    void begin(const TestPlan &plan, const QString &planText) override
    {
        Q_UNUSED(plan);
        Q_UNUSED(planText);
        if (m_state->failBegin) {
            throw std::runtime_error("disk full");
        }
        m_state->begun = true;
    }

    void append(const StepResult &result) override { m_state->results.append(result); }
    void transcript(const TranscriptEntry &entry) override { m_state->entries.append(entry); }
    void finish(const RunSummary &summary) override { m_state->summary = summary; }
    void abort(const QString &reason) override { m_state->aborted = reason; }

private:
    std::shared_ptr<ReportState> m_state;
};

ReportFactory makeReportFactory(QList<std::shared_ptr<ReportState>> *states, bool failBegin = false)
{
    return [states, failBegin]() {
        auto state = std::make_shared<ReportState>();
        state->failBegin = failBegin;
        states->append(state);
        return std::unique_ptr<ReportPort>(new FakeReport(state));
    };
}

// ---------------------------------------------------------- runtime harness

struct RuntimeHarness {
    FakeRawSource source;
    SerialSourceAdapter adapter;
    QList<std::shared_ptr<ReportState>> reports;
    std::unique_ptr<AutotestRuntime> runtime;

    explicit RuntimeHarness(bool failBegin = false) : adapter(&source)
    {
        runtime = std::make_unique<AutotestRuntime>(&adapter,
                                                    makeReportFactory(&reports, failBegin));
        adapter.subscribe(runtime.get());
        source.addSession(QStringLiteral("s1"), QStringLiteral("模拟口"), true);
        runtime->attach(QStringLiteral("s1"), QStringLiteral("模拟口"));
    }

    ~RuntimeHarness()
    {
        adapter.unsubscribe(runtime.get());
        runtime->shutdown();
        adapter.shutdown();
    }
};

struct ServiceHarness {
    FakeRawSource source;
    SerialSourceAdapter adapter;
    QList<std::shared_ptr<ReportState>> reports;
    std::unique_ptr<AutotestService> service;

    explicit ServiceHarness(bool failBegin = false) : adapter(&source)
    {
        source.addSession(QStringLiteral("s1"), QStringLiteral("已有会话"), true);
        service = std::make_unique<AutotestService>(&adapter,
                                                     makeReportFactory(&reports, failBegin));
    }

    ~ServiceHarness()
    {
        service->shutdown();
        adapter.shutdown();
    }
};

bool waitState(AutotestRuntime *runtime, RunState state, int timeoutMs = 3000)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (runtime->snapshot().state == state) {
            return true;
        }
        QTest::qWait(10);
    }
    return false;
}

bool waitService(AutotestService *service, RunState state, int timeoutMs = 3000)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (service->snapshot().state == state) {
            return true;
        }
        QTest::qWait(10);
    }
    return false;
}

void startPlan(RuntimeHarness &harness, const QString &text, int repeat = 1,
               bool stopOnFail = true)
{
    const TestPlan plan = parsePlan(text);
    harness.runtime->start(plan, text, repeat, stopOnFail);
}

void expectPlanError(const QString &text, const QString &fragment)
{
    try {
        parsePlan(text);
        QFAIL(qPrintable(QStringLiteral("plan unexpectedly parsed: %1").arg(text)));
    } catch (const PlanError &error) {
        const QString message = textOf(error);
        QVERIFY2(message.contains(fragment),
                 qPrintable(QStringLiteral("'%1' does not contain '%2'").arg(message, fragment)));
    }
}

// --------------------------------------------------------------- fake api

class FakeApi final : public AutotestApi {
public:
    QList<SourceChoice> sessions;
    RunSnapshot snap;
    QList<StepResult> res;
    QList<AutotestListener *> listeners;
    int startCalls = 0;
    QString lastPlan;
    int lastRepeat = -1;
    bool lastStopOnFail = false;
    bool throwOnStart = false;
    QString lastAttached;
    QString lastOpenedEndpoint;
    int lastOpenedBaud = 0;
    QString lastOpenedLabel;

    QList<SourceChoice> listSessions() override { return sessions; }
    bool isEndpointBusy(const QString &endpoint) override { Q_UNUSED(endpoint); return false; }

    QString openSerial(const QString &endpoint, int baudRate, const QString &label) override
    {
        lastOpenedEndpoint = endpoint;
        lastOpenedBaud = baudRate;
        lastOpenedLabel = label;
        SourceChoice choice;
        choice.sessionId = QStringLiteral("owned");
        choice.label = label.isEmpty() ? endpoint : label;
        choice.isOpen = true;
        sessions.append(choice);
        snap.sourceId = choice.sessionId;
        snap.sourceLabel = choice.label;
        return choice.sessionId;
    }

    void attach(const QString &sessionId) override
    {
        lastAttached = sessionId;
        snap.sourceId = sessionId;
        snap.sourceLabel = sessionId;
    }

    void detach(bool force) override
    {
        Q_UNUSED(force);
        snap.sourceId = std::nullopt;
        snap.sourceLabel = std::nullopt;
    }

    TestPlan loadPlan(const QString &text) override { return parsePlan(text); }

    void start(const QString &planText, int repeat, bool stopOnFail) override
    {
        if (throwOnStart) {
            throw RunError(QStringLiteral("坏计划"));
        }
        ++startCalls;
        lastPlan = planText;
        lastRepeat = repeat;
        lastStopOnFail = stopOnFail;
        snap.state = RunState::Running;
        snap.startedNs += 1;
        notifySnapshot();
    }

    void stop() override {}

    RunSnapshot snapshot() override { return snap; }
    QList<StepResult> results() override { return res; }

    Unsubscribe subscribe(AutotestListener *listener) override
    {
        listeners.append(listener);
        return [this, listener]() { listeners.removeAll(listener); };
    }

    void shutdown(double timeoutS) override { Q_UNUSED(timeoutS); }

    void notifySnapshot()
    {
        for (AutotestListener *listener : listeners) {
            listener->onSnapshot(snap);
        }
    }
};

// --------------------------------------------------------------- fake host

class FakeHost final : public egt::IToolHost {
public:
    egt::ServiceRegistry registry;
    QString workspacePath;
    QList<egt::PaneSpec> panes;
    QList<QWidget *> widgets;
    QList<QString> errors;

    void addPane(const egt::PaneSpec &pane) override
    {
        panes.append(pane);
        widgets.append(pane.create(nullptr));
    }
    void removePane(const QString &id) override { Q_UNUSED(id); }
    void setPaneTitle(const QString &id, const QString &title) override
    {
        Q_UNUSED(id);
        Q_UNUSED(title);
    }
    void reportError(const QString &message) override { errors.append(message); }
    void log(const QString &message) override { Q_UNUSED(message); }
    QString workspace() const override { return workspacePath; }
    egt::ServiceRegistry &services() override { return registry; }
};

} // namespace

class TestAutotest : public QObject {
    Q_OBJECT
private slots:
    // Plan / domain.
    void planTextSendAndRegex();
    void planHexSendAndExpect();
    void planDelayAndReceiveOnly();
    void planEncodingGbk();
    void planInvalidInputs();
    void planTooManySteps();
    void planSaveAndAssertions();
    void planPlaceholdersAndBlocks();
    void planSchemaErrors();
    void planDepthLimit();
    void matchingSpansChunks();
    void matchingBoundsBuffer();
    void variablesExtractAndSubstitute();
    void variablesChecksAndConditions();
    void hexParsing();

    // Report.
    void reportWritesAllFiles();
    void reportDirectoriesDoNotCollide();
    void reportAbortsAndTruncates();

    // Runtime.
    void runtimePassesAndReports();
    void runtimeTimeoutFails();
    void runtimeRetryResends();
    void runtimeStopEndsWait();
    void runtimeStopOnFailSkipsRest();
    void runtimeContinueOnFail();
    void runtimeRepeatWholePlan();
    void runtimeReceiveOnly();
    void runtimeIgnoresOtherSessions();
    void runtimeReportFailureIsAnError();
    void runtimeNewRunClearsResults();
    void runtimeReadWriteVariables();
    void runtimeAssertionRetries();
    void runtimeIfBranchPath();
    void runtimeElseBranchPath();
    void runtimeFixedRepeatPaths();
    void runtimeWhileLoop();
    void runtimeWhileExceedsMaxIterations();
    void runtimeSaveWaitsForSplitReply();

    // Service.
    void serviceAttachDoesNotOwn();
    void serviceOpenOwnsAndCloses();
    void serviceAttachRejectsUnknownAndClosed();
    void serviceStartValidatesSynchronously();
    void serviceRunPasses();
    void serviceDetachRefusedWhileRunningThenForce();
    void serviceShutdownIsIdempotent();
    void realSerialSourceRunsEchoPlan();

    // GUI.
    void paneDefaultsAndValidation();
    void paneSnapshotEnablesControls();
    void paneResultsAndTranscript();
    void paneBoundsTable();
    void paneStartAndLoadSave();
    void paneStartFailureIsShown();
    void openDialogCollectsEndpoint();
    void flowEditorTreeAndEdit();
    void flowEditorStructureActions();
    void flowEditorRejectsInvalidPlan();
    void moduleActivationOpensNoPort();
    void moduleWithoutSourceReportsError();
};

// ---------------------------------------------------------------- plan tests

void TestAutotest::planTextSendAndRegex()
{
    const TestPlan plan = parsePlan(
        QStringLiteral(R"JSON({"name":"demo","steps":[{"name":"s","send":"AT\r\n","expect":"OK","timeout_ms":1500,"retries":2,"delay_ms":250}]})JSON"));
    QCOMPARE(plan.name, QStringLiteral("demo"));
    QCOMPARE(plan.encoding, QStringLiteral("utf-8"));
    QCOMPARE(int(plan.steps.size()), 1);
    const Step &step = plan.steps.at(0);
    QVERIFY(step.send.has_value());
    QCOMPARE(*step.send, QByteArray("AT\r\n"));
    QVERIFY(step.expectText.has_value());
    QCOMPARE(step.expectText->pattern(), QStringLiteral("OK"));
    QVERIFY(!step.expectHex.has_value());
    QCOMPARE(step.timeoutS, 1.5);
    QCOMPARE(step.delayS, 0.25);
    QCOMPARE(step.retries, 2);
}

void TestAutotest::planHexSendAndExpect()
{
    const TestPlan plan = parsePlan(
        QStringLiteral(R"JSON({"steps":[{"name":"h","send_hex":"01 03","expect_hex":"01 03 02"}]})JSON"));
    const Step &step = plan.steps.at(0);
    QVERIFY(step.send.has_value());
    QCOMPARE(*step.send, QByteArray::fromHex("0103"));
    QVERIFY(step.expectHex.has_value());
    QCOMPARE(*step.expectHex, QByteArray::fromHex("010302"));
    QVERIFY(!step.expectText.has_value());
}

void TestAutotest::planDelayAndReceiveOnly()
{
    const TestPlan plan = parsePlan(
        QStringLiteral(R"JSON({"steps":[{"name":"wait","delay_ms":10},{"name":"boot","expect":"READY","timeout_ms":100}]})JSON"));
    QVERIFY(!plan.steps.at(0).send.has_value());
    QCOMPARE(plan.steps.at(0).delayS, 0.01);
    QVERIFY(!plan.steps.at(1).send.has_value());
    QVERIFY(plan.steps.at(1).expectText.has_value());
}

void TestAutotest::planEncodingGbk()
{
    const TestPlan plan = parsePlan(
        QString::fromUtf8(R"JSON({"encoding":"gbk","steps":[{"send":"你好","expect":"好"}]})JSON"));
    QCOMPARE(plan.encoding, QStringLiteral("gbk"));
    QVERIFY(plan.steps.at(0).send.has_value());
    QCOMPARE(*plan.steps.at(0).send, QByteArray::fromHex("C4E3BAC3"));
}

void TestAutotest::planInvalidInputs()
{
    expectPlanError(QStringLiteral("not json"), QStringLiteral("不是合法 JSON"));
    expectPlanError(QStringLiteral("[]"), QStringLiteral("顶层必须是"));
    expectPlanError(QStringLiteral(R"JSON({"steps":[]})JSON"), QStringLiteral("非空数组"));
    expectPlanError(QStringLiteral(R"JSON({"steps":[{"name":"x"}]})JSON"), QStringLiteral("既没有发送"));
    expectPlanError(QStringLiteral(R"JSON({"steps":[{"send":"a","send_hex":"00"}]})JSON"),
                    QStringLiteral("不能同时"));
    expectPlanError(QStringLiteral(R"JSON({"steps":[{"send_hex":"0"}]})JSON"),
                    QStringLiteral("HEX 格式"));
    expectPlanError(QStringLiteral(R"JSON({"steps":[{"send":"a","expect":"("}]})JSON"),
                    QStringLiteral("不是合法正则"));
    expectPlanError(QStringLiteral(R"JSON({"steps":[{"send":"a","timeout_ms":0}]})JSON"),
                    QStringLiteral("timeout_ms"));
    expectPlanError(QStringLiteral(R"JSON({"steps":[{"send":"a","retries":99}]})JSON"),
                    QStringLiteral("retries"));
    expectPlanError(QStringLiteral(R"JSON({"steps":[{"send":"a","unknown":1}]})JSON"),
                    QStringLiteral("未知字段"));
    expectPlanError(QStringLiteral(R"JSON({"encoding":"nope","steps":[{"send":"a"}]})JSON"),
                    QStringLiteral("不认识的编码"));
    expectPlanError(QStringLiteral(R"JSON({"steps":[{"send":"a"}],"extra":1})JSON"),
                    QStringLiteral("未知字段"));
}

void TestAutotest::planTooManySteps()
{
    QStringList steps;
    for (int i = 0; i < MAX_STEPS + 1; ++i) {
        steps.append(QStringLiteral(R"JSON({"send":"a"})JSON"));
    }
    expectPlanError(QStringLiteral(R"JSON({"steps":[%1]})JSON").arg(steps.join(QLatin1Char(','))),
                    QStringLiteral("步骤太多"));
}

void TestAutotest::planSaveAndAssertions()
{
    const TestPlan plan = parsePlan(
        QStringLiteral(R"JSON({"steps":[{"send_hex":"01 03","expect_hex":"01 03","save":"v","save_hex":"2:2","save_int":"u16be","min":10,"max":20}]})JSON"));
    const Step &step = plan.steps.at(0);
    QVERIFY(step.save.has_value());
    QCOMPARE(step.save->name, QStringLiteral("v"));
    QCOMPARE(*step.save->hexOffset, qint64(2));
    QCOMPARE(*step.save->hexLength, qint64(2));
    QVERIFY(step.assertions.has_value());
    QCOMPARE(*step.assertions->minimum, 10.0);
    QCOMPARE(*step.assertions->maximum, 20.0);
}

void TestAutotest::planPlaceholdersAndBlocks()
{
    const TestPlan plan = parsePlan(
        QStringLiteral(R"JSON({"steps":[{"send":"VER?","expect":"VER=(\d+)","save":"ver","save_regex":"VER=(\d+)"},{"send":"SET {{ver}}"},{"send_hex":"01 06 {{ver}}"},{"type":"if","name":"条件","condition":{"var":"ver","op":"==","value":1},"then":[{"send":"A"}],"else":[{"send":"B"}]},{"type":"repeat","times":3,"steps":[{"send":"C"}]}]})JSON"));
    const Step &read = plan.steps.at(0);
    QVERIFY(read.save.has_value());
    QVERIFY(!plan.steps.at(1).send.has_value());
    QVERIFY(plan.steps.at(1).sendText.has_value());
    QCOMPARE(*plan.steps.at(1).sendText, QStringLiteral("SET {{ver}}"));
    QVERIFY(plan.steps.at(2).sendHex.has_value());
    QCOMPARE(plan.steps.at(3).kind, Step::Kind::If);
    QCOMPARE(plan.steps.at(3).condition->var, QStringLiteral("ver"));
    QCOMPARE(plan.steps.at(4).kind, Step::Kind::Repeat);
    QCOMPARE(*plan.steps.at(4).times, 3);
}

void TestAutotest::planSchemaErrors()
{
    expectPlanError(
        QStringLiteral(R"JSON({"steps":[{"send":"a","save":"v","save_hex":"1:2"}]})JSON"),
        QStringLiteral("需要 expect"));
    expectPlanError(
        QStringLiteral(R"JSON({"steps":[{"send":"a","expect":"a","save":"v","save_regex":"a"}]})JSON"),
        QStringLiteral("捕获组"));
    expectPlanError(QStringLiteral(R"JSON({"steps":[{"send":"{{missing}}"}]})JSON"),
                    QStringLiteral("未定义"));
    expectPlanError(
        QStringLiteral(R"JSON({"steps":[{"type":"if","condition":{"var":"x","op":"==","value":1},"then":[{"send":"a"}]}]})JSON"),
        QStringLiteral("未定义"));
    expectPlanError(
        QStringLiteral(R"JSON({"steps":[{"type":"repeat","times":2,"while":{"var":"x","op":"exists"},"steps":[{"send":"a"}]}]})JSON"),
        QStringLiteral("只能给"));
    expectPlanError(
        QStringLiteral(R"JSON({"steps":[{"type":"if","condition":{"var":"x","op":">","value":"a"},"then":[{"send":"a"}]}]})JSON"),
        QStringLiteral("必须是数字"));
    expectPlanError(QStringLiteral(R"JSON({"steps":[{"type":"repeat","times":2,"steps":[]}]})JSON"),
                    QStringLiteral("不能为空"));
    expectPlanError(
        QStringLiteral(R"JSON({"steps":[{"send":"a","save":"v","save_hex":"1:2","save_regex":"(a)"}]})JSON"),
        QStringLiteral("只能给"));
    expectPlanError(
        QStringLiteral(R"JSON({"steps":[{"send":"a","save":"v","save_hex":"x","expect":"a"}]})JSON"),
        QStringLiteral("偏移:长度"));
    expectPlanError(
        QStringLiteral(R"JSON({"steps":[{"send":"a","save":"v","save_hex":"1:2","save_int":"u64"}]})JSON"),
        QStringLiteral("save_int"));
    expectPlanError(
        QStringLiteral(R"JSON({"steps":[{"send_hex":"01","expect_hex":"01","save":"v","save_hex":"0:1","save_int":"u8","min":5,"max":1}]})JSON"),
        QStringLiteral("min 不能大于 max"));
    expectPlanError(
        QStringLiteral(R"JSON({"steps":[{"type":"if","condition":{"var":"x","op":"=="},"then":[{"send":"a"}]}]})JSON"),
        QStringLiteral("需要 value"));
    expectPlanError(
        QStringLiteral(R"JSON({"steps":[{"type":"if","condition":{"var":"x","op":"exists","value":1},"then":[{"send":"a"}]}]})JSON"),
        QStringLiteral("不接受 value"));
}

void TestAutotest::planDepthLimit()
{
    QString step = QStringLiteral(R"JSON({"send":"a"})JSON");
    for (int i = 0; i < 4; ++i) {
        step = QStringLiteral(R"JSON({"type":"repeat","times":1,"steps":[%1]})JSON").arg(step);
    }
    // Four nested repeats are allowed (depth 5 including the top level).
    parsePlan(QStringLiteral(R"JSON({"steps":[%1]})JSON").arg(step));
    step = QStringLiteral(R"JSON({"type":"repeat","times":1,"steps":[%1]})JSON").arg(step);
    expectPlanError(QStringLiteral(R"JSON({"steps":[%1]})JSON").arg(step), QStringLiteral("嵌套超过"));
}

void TestAutotest::matchingSpansChunks()
{
    const TestPlan hexPlan =
        parsePlan(QStringLiteral(R"JSON({"steps":[{"send_hex":"00","expect_hex":"01 03"}]})JSON"));
    ResponseBuffer hexBuffer(hexPlan.steps.at(0), hexPlan.encoding);
    QVERIFY(!hexBuffer.feed(QByteArray::fromHex("0001")));
    QVERIFY(hexBuffer.feed(QByteArray::fromHex("03")));

    const TestPlan textPlan =
        parsePlan(QStringLiteral(R"JSON({"steps":[{"send":"a","expect":"VER=\\d+"}]})JSON"));
    ResponseBuffer textBuffer(textPlan.steps.at(0), textPlan.encoding);
    QVERIFY(!textBuffer.feed(QByteArrayLiteral("VER=")));
    QVERIFY(textBuffer.feed(QByteArrayLiteral("12\r\n")));

    const TestPlan plain = parsePlan(QStringLiteral(R"JSON({"steps":[{"send":"a"}]})JSON"));
    ResponseBuffer plainBuffer(plain.steps.at(0), plain.encoding);
    QVERIFY(!plainBuffer.feed(QByteArrayLiteral("anything")));
}

void TestAutotest::matchingBoundsBuffer()
{
    const TestPlan plan =
        parsePlan(QStringLiteral(R"JSON({"steps":[{"send":"a","expect":"OK"}]})JSON"));
    ResponseBuffer buffer(plan.steps.at(0), plan.encoding);
    buffer.feed(QByteArray(MAX_RESPONSE_BYTES + 10, 'x'));
    QVERIFY(buffer.overflowed());
    QCOMPARE(buffer.data().size(), MAX_RESPONSE_BYTES);
}

void TestAutotest::variablesExtractAndSubstitute()
{
    SaveSpec save;
    save.name = QStringLiteral("v");
    save.hexOffset = 2;
    save.hexLength = 2;
    save.integerFormat = QStringLiteral("u16be");
    const SavedValue value =
        extractValue(save, QByteArray::fromHex("0103006400"), QStringLiteral("utf-8"));
    QVERIFY(value.raw.has_value());
    QCOMPARE(*value.raw, QByteArray::fromHex("0064"));
    QCOMPARE(value.text, QStringLiteral("00 64"));
    QCOMPARE(*value.number, 100.0);

    SaveSpec signedSave;
    signedSave.name = QStringLiteral("v");
    signedSave.hexOffset = 0;
    signedSave.hexLength = 2;
    signedSave.integerFormat = QStringLiteral("s16be");
    QCOMPARE(extractValue(signedSave, QByteArray::fromHex("FF9C"), QStringLiteral("utf-8"))
                  .number.value_or(0.0),
             -100.0);
    signedSave.integerFormat = QStringLiteral("u16le");
    QCOMPARE(extractValue(signedSave, QByteArray::fromHex("6400"), QStringLiteral("utf-8"))
                  .number.value_or(0.0),
             100.0);

    SaveSpec regexSave;
    regexSave.name = QStringLiteral("v");
    regexSave.regex = QRegularExpression(QStringLiteral("VER=(\\d+)"));
    const SavedValue regexValue =
        extractValue(regexSave, QByteArrayLiteral("VER=123\r\n"), QStringLiteral("utf-8"));
    QCOMPARE(regexValue.text, QStringLiteral("123"));
    QVERIFY(!regexValue.raw.has_value());

    SaveSpec shortSave;
    shortSave.name = QStringLiteral("v");
    shortSave.hexOffset = 3;
    shortSave.hexLength = 4;
    try {
        extractValue(shortSave, QByteArray::fromHex("0102"), QStringLiteral("utf-8"));
        QFAIL("short slice did not throw");
    } catch (const ValueFormatError &error) {
        QVERIFY(textOf(error).contains(QStringLiteral("取不到")));
    }

    QHash<QString, SavedValue> variables;
    SavedValue a;
    a.text = QStringLiteral("10");
    SavedValue b;
    b.text = QStringLiteral("20");
    variables.insert(QStringLiteral("a"), a);
    variables.insert(QStringLiteral("b"), b);
    QCOMPARE(substituteText(QStringLiteral("x={{a}}, y={{ b }}"), variables),
             QStringLiteral("x=10, y=20"));

    SavedValue rawValue;
    rawValue.text = QStringLiteral("00 64");
    rawValue.raw = QByteArray::fromHex("0064");
    QHash<QString, SavedValue> rawVars;
    rawVars.insert(QStringLiteral("v"), rawValue);
    QCOMPARE(substituteHex(QStringLiteral("01 06 {{v}}"), rawVars),
             QStringLiteral("01 06 00 64"));

    SavedValue textOnly;
    textOnly.text = QStringLiteral("abc");
    QHash<QString, SavedValue> textVars;
    textVars.insert(QStringLiteral("v"), textOnly);
    try {
        substituteHex(QStringLiteral("01 {{v}}"), textVars);
        QFAIL("text-only variable accepted in hex");
    } catch (const VariableLookupError &error) {
        QVERIFY(textOf(error).contains(QStringLiteral("没有原始字节")));
    }
    try {
        substituteText(QStringLiteral("{{ghost}}"), {});
        QFAIL("missing variable did not throw");
    } catch (const VariableLookupError &error) {
        QVERIFY(textOf(error).contains(QStringLiteral("还没有值")));
    }
}

void TestAutotest::variablesChecksAndConditions()
{
    SaveSpec save;
    save.name = QStringLiteral("v");
    save.integerFormat = QStringLiteral("u16be");
    SavedValue value;
    value.text = QStringLiteral("100");
    value.number = 100.0;
    checkAssertions(save, value, 10.0, 200.0, std::nullopt);

    try {
        checkAssertions(save, value, 200.0, std::nullopt, std::nullopt);
        QFAIL("min assertion did not fail");
    } catch (const ValueFormatError &error) {
        QVERIFY(textOf(error).contains(QStringLiteral("< min")));
    }
    try {
        checkAssertions(save, value, std::nullopt, 50.0, std::nullopt);
        QFAIL("max assertion did not fail");
    } catch (const ValueFormatError &error) {
        QVERIFY(textOf(error).contains(QStringLiteral("> max")));
    }
    try {
        checkAssertions(save, value, std::nullopt, std::nullopt, 101.0);
        QFAIL("equals assertion did not fail");
    } catch (const ValueFormatError &error) {
        QVERIFY(textOf(error).contains(QStringLiteral("!=")));
    }
    SavedValue textValue;
    textValue.text = QStringLiteral("aa bb");
    try {
        checkAssertions(save, textValue, 1.0, 2.0, std::nullopt);
        QFAIL("number-less assertion did not fail");
    } catch (const ValueFormatError &error) {
        QVERIFY(textOf(error).contains(QStringLiteral("没有数值")));
    }

    QHash<QString, SavedValue> variables;
    SavedValue number;
    number.text = QStringLiteral("100");
    number.number = 100.0;
    variables.insert(QStringLiteral("n"), number);
    SavedValue text;
    text.text = QStringLiteral("OK");
    variables.insert(QStringLiteral("t"), text);
    Condition ge{QStringLiteral("n"), QStringLiteral(">="), QJsonValue(100)};
    Condition lt{QStringLiteral("n"), QStringLiteral("<"), QJsonValue(50)};
    Condition eq{QStringLiteral("t"), QStringLiteral("=="), QJsonValue(QStringLiteral("OK"))};
    Condition ne{QStringLiteral("t"), QStringLiteral("!="), QJsonValue(QStringLiteral("NO"))};
    Condition exists{QStringLiteral("ghost"), QStringLiteral("exists"), QJsonValue()};
    Condition notExists{QStringLiteral("ghost"), QStringLiteral("not_exists"), QJsonValue()};
    QVERIFY(conditionHolds(ge, variables));
    QVERIFY(!conditionHolds(lt, variables));
    QVERIFY(conditionHolds(eq, variables));
    QVERIFY(conditionHolds(ne, variables));
    QVERIFY(!conditionHolds(exists, variables));
    QVERIFY(conditionHolds(notExists, variables));
    try {
        conditionHolds(Condition{QStringLiteral("ghost"), QStringLiteral("=="), QJsonValue(1)}, {});
        QFAIL("missing condition variable did not throw");
    } catch (const VariableLookupError &) {
    }
    try {
        conditionHolds(Condition{QStringLiteral("t"), QStringLiteral(">"), QJsonValue(1)},
                       variables);
        QFAIL("textual numeric comparison did not throw");
    } catch (const ValueFormatError &error) {
        QVERIFY(textOf(error).contains(QStringLiteral("没有数值")));
    }
}

void TestAutotest::hexParsing()
{
    QByteArray bytes;
    QString error;
    QVERIFY(parseHex(QStringLiteral("0x01 0xA0,02;03:04-05"), &bytes, &error));
    QCOMPARE(bytes, QByteArray::fromHex("01A002030405"));
    QVERIFY(parseHex(QString(), &bytes, &error));
    QVERIFY(bytes.isEmpty());
    QVERIFY(!parseHex(QStringLiteral("zz"), &bytes, &error));
    QVERIFY(error.contains(QStringLiteral("invalid hex")));
    QVERIFY(!parseHex(QStringLiteral("0"), &bytes, &error));
    QVERIFY(error.contains(QStringLiteral("odd number")));
    QCOMPARE(formatHex(QByteArray::fromHex("01a0ff")), QStringLiteral("01 A0 FF"));
}

// -------------------------------------------------------------- report tests

void TestAutotest::reportWritesAllFiles()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString planText =
        QStringLiteral(R"JSON({"name": "demo", "steps": [{"send": "AT", "expect": "OK"}]})JSON");
    const TestPlan plan = parsePlan(planText);
    ReportWriter writer(temp.filePath(QStringLiteral("sessions")));
    writer.begin(plan, planText);
    writer.transcript(TranscriptEntry{1700000000000000000LL, SerialDirection::Tx,
                                      QByteArrayLiteral("AT")});
    StepResult result;
    result.iteration = 1;
    result.index = 0;
    result.name = QStringLiteral("s");
    result.verdict = Verdict::Pass;
    result.attempts = 1;
    result.elapsedMs = 12;
    result.sent = QByteArrayLiteral("AT");
    result.received = QByteArrayLiteral("OK");
    writer.append(result);
    writer.transcript(TranscriptEntry{1700000000100000000LL, SerialDirection::Rx,
                                      QByteArrayLiteral("OK")});
    RunSummary summary;
    summary.planName = QStringLiteral("demo");
    summary.startedNs = 1700000000000000000LL;
    summary.finishedNs = 1700000001000000000LL;
    summary.passed = 1;
    summary.reportDir = writer.directory();
    writer.finish(summary);

    const QDir report(writer.directory());
    QVERIFY(QFileInfo::exists(report.filePath(QStringLiteral("plan.json"))));
    QFile planFile(report.filePath(QStringLiteral("plan.json")));
    QVERIFY(planFile.open(QIODevice::ReadOnly));
    QCOMPARE(QString::fromUtf8(planFile.readAll()), planText);

    QFile csv(report.filePath(QStringLiteral("report.csv")));
    QVERIFY(csv.open(QIODevice::ReadOnly));
    const QByteArray csvBytes = csv.readAll();
    QCOMPARE(csvBytes.left(3), QByteArray("\xEF\xBB\xBF", 3));
    const QStringList rows =
        QString::fromUtf8(csvBytes.mid(3)).split(QStringLiteral("\r\n"), Qt::SkipEmptyParts);
    QVERIFY(rows.size() >= 2);
    const QStringList header = rows.at(0).split(QLatin1Char(','));
    QCOMPARE(header.at(0), QStringLiteral("轮次"));
    const QStringList first = rows.at(1).split(QLatin1Char(','));
    QCOMPARE(first.at(3), QStringLiteral("PASS"));
    QCOMPARE(first.at(6), QStringLiteral("41 54"));

    QFile transcript(report.filePath(QStringLiteral("transcript.log")));
    QVERIFY(transcript.open(QIODevice::ReadOnly));
    const QString transcriptText = QString::fromUtf8(transcript.readAll());
    QVERIFY(transcriptText.contains(QStringLiteral("TX 41 54")));
    QVERIFY(transcriptText.contains(QStringLiteral("RX 4F 4B")));

    QFile summaryFile(report.filePath(QStringLiteral("summary.txt")));
    QVERIFY(summaryFile.open(QIODevice::ReadOnly));
    const QString summaryText = QString::fromUtf8(summaryFile.readAll());
    QVERIFY(summaryText.contains(QStringLiteral("结论：PASS")));
    QVERIFY(summaryText.contains(QStringLiteral("通过：1")));
}

void TestAutotest::reportDirectoriesDoNotCollide()
{
    QTemporaryDir temp;
    const QString planText = QStringLiteral(R"JSON({"steps":[{"send":"A"}]})JSON");
    const TestPlan plan = parsePlan(planText);
    ReportWriter first(temp.filePath(QStringLiteral("sessions")));
    first.begin(plan, planText);
    ReportWriter second(temp.filePath(QStringLiteral("sessions")));
    second.begin(plan, planText);
    QVERIFY(first.directory() != second.directory());
}

void TestAutotest::reportAbortsAndTruncates()
{
    QTemporaryDir temp;
    const QString planText = QStringLiteral(R"JSON({"steps":[{"send":"A"}]})JSON");
    const TestPlan plan = parsePlan(planText);
    ReportWriter writer(temp.filePath(QStringLiteral("sessions")));
    writer.begin(plan, planText);
    writer.abort(QStringLiteral("串口掉了"));
    QFile errorFile(QDir(writer.directory()).filePath(QStringLiteral("error.txt")));
    QVERIFY(errorFile.open(QIODevice::ReadOnly));
    QVERIFY(QString::fromUtf8(errorFile.readAll()).contains(QStringLiteral("串口掉了")));

    writer.transcript(TranscriptEntry{0, SerialDirection::Rx, QByteArray(5000, 'x')});
    QFile transcript(QDir(writer.directory()).filePath(QStringLiteral("transcript.log")));
    QVERIFY(transcript.open(QIODevice::ReadOnly));
    QVERIFY(QString::fromUtf8(transcript.readAll())
                .contains(QStringLiteral("共 5000 字节")));
}

// ------------------------------------------------------------- runtime tests

void TestAutotest::runtimePassesAndReports()
{
    RuntimeHarness harness;
    harness.source.onSend = [&harness](const QByteArray &) {
        harness.source.emitChunk(QByteArrayLiteral("OK"));
    };
    startPlan(harness,
              QStringLiteral(R"JSON({"name":"demo","steps":[{"name":"握手","send":"AT","expect":"OK","timeout_ms":500}]})JSON"));
    QVERIFY(waitState(harness.runtime.get(), RunState::Finished));
    const QList<StepResult> results = harness.runtime->results();
    QCOMPARE(int(results.size()), 1);
    QCOMPARE(results.at(0).verdict, Verdict::Pass);
    QCOMPARE(results.at(0).sent, QByteArrayLiteral("AT"));
    QCOMPARE(results.at(0).received, QByteArrayLiteral("OK"));
    QCOMPARE(harness.reports.size(), 1);
    QCOMPARE(harness.reports.at(0)->summary.passed, 1);
    QCOMPARE(int(harness.reports.at(0)->entries.size()), 2);
    QCOMPARE(harness.reports.at(0)->entries.at(0).direction, SerialDirection::Tx);
    QCOMPARE(harness.reports.at(0)->entries.at(1).direction, SerialDirection::Rx);
}

void TestAutotest::runtimeTimeoutFails()
{
    RuntimeHarness harness;
    startPlan(harness,
              QStringLiteral(R"JSON({"steps":[{"name":"握手","send":"AT","expect":"OK","timeout_ms":30}]})JSON"));
    QVERIFY(waitState(harness.runtime.get(), RunState::Finished));
    const QList<StepResult> results = harness.runtime->results();
    QCOMPARE(results.at(0).verdict, Verdict::Fail);
    QVERIFY(results.at(0).error.contains(QStringLiteral("超时")));
}

void TestAutotest::runtimeRetryResends()
{
    RuntimeHarness harness;
    int calls = 0;
    harness.source.onSend = [&harness, &calls](const QByteArray &) {
        ++calls;
        if (calls == 2) {
            harness.source.emitChunk(QByteArrayLiteral("OK"));
        }
    };
    startPlan(harness,
              QStringLiteral(R"JSON({"steps":[{"name":"握手","send":"AT","expect":"OK","timeout_ms":30,"retries":1}]})JSON"));
    QVERIFY(waitState(harness.runtime.get(), RunState::Finished));
    const QList<StepResult> results = harness.runtime->results();
    QCOMPARE(results.at(0).verdict, Verdict::Pass);
    QCOMPARE(results.at(0).attempts, 2);
    QCOMPARE(harness.source.sent.size(), 2);
}

void TestAutotest::runtimeStopEndsWait()
{
    RuntimeHarness harness;
    startPlan(harness,
              QStringLiteral(R"JSON({"steps":[{"name":"等","send":"AT","expect":"NEVER","timeout_ms":5000}]})JSON"));
    QVERIFY(waitState(harness.runtime.get(), RunState::Running));
    harness.runtime->stop();
    QVERIFY(waitState(harness.runtime.get(), RunState::Stopped));
    QCOMPARE(harness.runtime->snapshot().skipped, 1);
    QCOMPARE(harness.reports.at(0)->summary.skipped, 1);
}

void TestAutotest::runtimeStopOnFailSkipsRest()
{
    RuntimeHarness harness;
    startPlan(harness,
              QStringLiteral(R"JSON({"steps":[{"name":"失败","send":"A","expect":"OK","timeout_ms":20},{"name":"后续","send":"B","expect":"OK","timeout_ms":20}]})JSON"),
              2, true);
    QVERIFY(waitState(harness.runtime.get(), RunState::Finished));
    const RunSnapshot snapshot = harness.runtime->snapshot();
    QCOMPARE(snapshot.passed, 0);
    QCOMPARE(snapshot.failed, 1);
    QCOMPARE(snapshot.skipped, 3);
    QCOMPARE(int(harness.runtime->results().size()), 1);
    QCOMPARE(harness.reports.at(0)->summary.skipped, 3);
}

void TestAutotest::runtimeContinueOnFail()
{
    RuntimeHarness harness;
    harness.source.onSend = [&harness](const QByteArray &payload) {
        if (payload == QByteArrayLiteral("B")) {
            harness.source.emitChunk(QByteArrayLiteral("OK"));
        }
    };
    startPlan(harness,
              QStringLiteral(R"JSON({"steps":[{"name":"失败","send":"A","expect":"OK","timeout_ms":20,"continue_on_fail":true},{"name":"后续","send":"B","expect":"OK","timeout_ms":200}]})JSON"));
    QVERIFY(waitState(harness.runtime.get(), RunState::Finished));
    QCOMPARE(harness.runtime->snapshot().passed, 1);
    QCOMPARE(harness.runtime->snapshot().failed, 1);
}

void TestAutotest::runtimeRepeatWholePlan()
{
    RuntimeHarness harness;
    harness.source.onSend = [&harness](const QByteArray &) {
        harness.source.emitChunk(QByteArrayLiteral("OK"));
    };
    startPlan(harness,
              QStringLiteral(R"JSON({"steps":[{"name":"握手","send":"AT","expect":"OK","timeout_ms":200}]})JSON"),
              2);
    QVERIFY(waitState(harness.runtime.get(), RunState::Finished));
    QCOMPARE(int(harness.runtime->results().size()), 2);
    QCOMPARE(harness.runtime->snapshot().passed, 2);
}

void TestAutotest::runtimeReceiveOnly()
{
    RuntimeHarness harness;
    startPlan(harness,
              QStringLiteral(R"JSON({"steps":[{"name":"启动","expect":"READY","timeout_ms":500}]})JSON"));
    QVERIFY(waitState(harness.runtime.get(), RunState::Running));
    harness.source.emitChunk(QByteArrayLiteral("READY"));
    QVERIFY(waitState(harness.runtime.get(), RunState::Finished));
    QCOMPARE(harness.runtime->results().at(0).verdict, Verdict::Pass);
}

void TestAutotest::runtimeIgnoresOtherSessions()
{
    RuntimeHarness harness;
    startPlan(harness,
              QStringLiteral(R"JSON({"steps":[{"name":"握手","send":"AT","expect":"OK","timeout_ms":80}]})JSON"));
    QVERIFY(waitState(harness.runtime.get(), RunState::Running));
    harness.source.emitChunk(QByteArrayLiteral("OK"), QStringLiteral("other"));
    QVERIFY(waitState(harness.runtime.get(), RunState::Finished));
    QCOMPARE(harness.runtime->results().at(0).verdict, Verdict::Fail);
}

void TestAutotest::runtimeReportFailureIsAnError()
{
    RuntimeHarness harness(true);
    harness.source.onSend = [&harness](const QByteArray &) {
        harness.source.emitChunk(QByteArrayLiteral("OK"));
    };
    startPlan(harness,
              QStringLiteral(R"JSON({"steps":[{"name":"握手","send":"AT","expect":"OK","timeout_ms":100}]})JSON"));
    QVERIFY(waitState(harness.runtime.get(), RunState::Error));
    QVERIFY(harness.runtime->snapshot().error->contains(QStringLiteral("报告")));
}

void TestAutotest::runtimeNewRunClearsResults()
{
    RuntimeHarness harness;
    harness.source.onSend = [&harness](const QByteArray &) {
        harness.source.emitChunk(QByteArrayLiteral("OK"));
    };
    const QString plan =
        QStringLiteral(R"JSON({"steps":[{"name":"握手","send":"AT","expect":"OK","timeout_ms":200}]})JSON");
    startPlan(harness, plan);
    QVERIFY(waitState(harness.runtime.get(), RunState::Finished));
    QCOMPARE(int(harness.runtime->results().size()), 1);
    const qint64 firstStarted = harness.runtime->snapshot().startedNs;
    startPlan(harness, plan);
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 3000 && harness.runtime->snapshot().startedNs == firstStarted) {
        QTest::qWait(10);
    }
    QVERIFY(waitState(harness.runtime.get(), RunState::Finished));
    QCOMPARE(int(harness.runtime->results().size()), 1);
}

void TestAutotest::runtimeReadWriteVariables()
{
    RuntimeHarness harness;
    harness.source.onSend = [&harness](const QByteArray &payload) {
        if (payload == QByteArray::fromHex("0103")) {
            harness.source.emitChunk(QByteArray::fromHex("01030064"));
        }
    };
    startPlan(harness,
              QStringLiteral(R"JSON({"steps":[{"name":"读","send_hex":"01 03","expect_hex":"01 03","save":"v","save_hex":"2:2","save_int":"u16be","min":100,"max":100},{"name":"写","send_hex":"01 06 {{v}}"}]})JSON"));
    QVERIFY(waitState(harness.runtime.get(), RunState::Finished));
    QCOMPARE(harness.source.sent.at(0), QByteArray::fromHex("0103"));
    QCOMPARE(harness.source.sent.at(1), QByteArray::fromHex("01060064"));
    const QList<StepResult> results = harness.runtime->results();
    QCOMPARE(results.at(0).verdict, Verdict::Pass);
    QCOMPARE(results.at(1).verdict, Verdict::Pass);
}

void TestAutotest::runtimeAssertionRetries()
{
    RuntimeHarness harness;
    int calls = 0;
    harness.source.onSend = [&harness, &calls](const QByteArray &) {
        harness.source.emitChunk(calls == 0 ? QByteArray::fromHex("01030032")
                                       : QByteArray::fromHex("01030064"));
        ++calls;
    };
    startPlan(harness,
              QStringLiteral(R"JSON({"steps":[{"name":"读","send_hex":"01 03","expect_hex":"01 03","retries":1,"save":"v","save_hex":"2:2","save_int":"u16be","min":100}]})JSON"));
    QVERIFY(waitState(harness.runtime.get(), RunState::Finished));
    const StepResult result = harness.runtime->results().at(0);
    QCOMPARE(result.verdict, Verdict::Pass);
    QCOMPARE(result.attempts, 2);
    QCOMPARE(harness.source.sent.size(), 2);
}

void TestAutotest::runtimeIfBranchPath()
{
    RuntimeHarness harness;
    harness.source.onSend = [&harness](const QByteArray &payload) {
        if (payload == QByteArrayLiteral("READ")) {
            harness.source.emitChunk(QByteArrayLiteral("1"));
        }
    };
    startPlan(harness,
              QStringLiteral(R"JSON({"steps":[{"name":"读","send":"READ","expect":"\\d+","save":"x","save_regex":"(\\d+)","save_int":"u8"},{"type":"if","name":"分支","condition":{"var":"x","op":"==","value":1},"then":[{"name":"是","send":"A"}],"else":[{"name":"否","send":"B"}]}]})JSON"));
    QVERIFY(waitState(harness.runtime.get(), RunState::Finished));
    QCOMPARE(harness.source.sent.size(), 2);
    QCOMPARE(harness.source.sent.at(1), QByteArrayLiteral("A"));
    const QList<StepResult> branchResults = harness.runtime->results();
    QCOMPARE(branchResults.last().path, QStringLiteral("2.then.1"));
}

void TestAutotest::runtimeElseBranchPath()
{
    RuntimeHarness harness;
    harness.source.onSend = [&harness](const QByteArray &payload) {
        if (payload == QByteArrayLiteral("READ")) {
            harness.source.emitChunk(QByteArrayLiteral("0"));
        }
    };
    startPlan(harness,
              QStringLiteral(R"JSON({"steps":[{"name":"读","send":"READ","expect":"\\d+","save":"x","save_regex":"(\\d+)","save_int":"u8"},{"type":"if","name":"分支","condition":{"var":"x","op":"==","value":1},"then":[{"name":"是","send":"A"}],"else":[{"name":"否","send":"B"}]}]})JSON"));
    QVERIFY(waitState(harness.runtime.get(), RunState::Finished));
    const QList<StepResult> results = harness.runtime->results();
    QCOMPARE(results.last().path, QStringLiteral("2.else.1"));
    QCOMPARE(harness.source.sent.at(1), QByteArrayLiteral("B"));
}

void TestAutotest::runtimeFixedRepeatPaths()
{
    RuntimeHarness harness;
    startPlan(harness,
              QStringLiteral(R"JSON({"steps":[{"type":"repeat","name":"三次","times":3,"steps":[{"name":"发","send":"X"}]}]})JSON"));
    QVERIFY(waitState(harness.runtime.get(), RunState::Finished));
    QCOMPARE(harness.source.sent.size(), 3);
    const QList<StepResult> results = harness.runtime->results();
    QCOMPARE(results.at(0).path, QStringLiteral("1.1.1"));
    QCOMPARE(results.at(1).path, QStringLiteral("1.2.1"));
    QCOMPARE(results.at(2).path, QStringLiteral("1.3.1"));
}

void TestAutotest::runtimeWhileLoop()
{
    RuntimeHarness harness;
    QList<QByteArray> replies = {QByteArrayLiteral("3"), QByteArrayLiteral("2"),
                                 QByteArrayLiteral("1"), QByteArrayLiteral("0")};
    int calls = 0;
    harness.source.onSend = [&harness, &replies, &calls](const QByteArray &payload) {
        if (payload == QByteArrayLiteral("READ")) {
            harness.source.emitChunk(replies.at(std::min(calls, int(replies.size()) - 1)));
            ++calls;
        }
    };
    startPlan(harness,
              QStringLiteral(R"JSON({"steps":[{"name":"初值","send":"READ","expect":"\\d+","save":"n","save_regex":"(\\d+)","save_int":"u8"},{"type":"repeat","name":"倒数","while":{"var":"n","op":">","value":0},"max_iterations":10,"steps":[{"name":"读下一个","send":"READ","expect":"\\d+","save":"n","save_regex":"(\\d+)","save_int":"u8"}]}]})JSON"));
    QVERIFY(waitState(harness.runtime.get(), RunState::Finished));
    QCOMPARE(harness.source.sent.size(), 4);
    QCOMPARE(harness.runtime->snapshot().failed, 0);
}

void TestAutotest::runtimeWhileExceedsMaxIterations()
{
    RuntimeHarness harness;
    harness.source.onSend = [&harness](const QByteArray &payload) {
        if (payload == QByteArrayLiteral("READ")) {
            harness.source.emitChunk(QByteArrayLiteral("1"));
        }
    };
    startPlan(harness,
              QStringLiteral(R"JSON({"steps":[{"name":"初值","send":"READ","expect":"\\d+","save":"n","save_regex":"(\\d+)","save_int":"u8"},{"type":"repeat","name":"死循环","while":{"var":"n","op":"==","value":1},"max_iterations":2,"steps":[{"name":"发","send":"X"}]}]})JSON"));
    QVERIFY(waitState(harness.runtime.get(), RunState::Error));
    QVERIFY(harness.runtime->snapshot().error->contains(QStringLiteral("max_iterations")));
    QVERIFY(!harness.reports.at(0)->aborted.isEmpty());
}

void TestAutotest::runtimeSaveWaitsForSplitReply()
{
    RuntimeHarness harness;
    harness.source.onSend = [&harness](const QByteArray &) {
        harness.source.emitChunk(QByteArray::fromHex("0103"));
        std::thread delayed([&harness]() {
            QThread::msleep(50);
            harness.source.emitChunk(QByteArray::fromHex("0064"));
        });
        delayed.detach();
    };
    startPlan(harness,
              QStringLiteral(R"JSON({"steps":[{"name":"读","send_hex":"01 03","expect_hex":"01 03","timeout_ms":1000,"save":"v","save_hex":"2:2","save_int":"u16be","equals":100}]})JSON"));
    const bool finished = waitState(harness.runtime.get(), RunState::Finished, 2000);
    QThread::msleep(80);
    QVERIFY(finished);
    QCOMPARE(harness.runtime->results().at(0).verdict, Verdict::Pass);
}

// ------------------------------------------------------------- service tests

void TestAutotest::serviceAttachDoesNotOwn()
{
    ServiceHarness harness;
    harness.service->attach(QStringLiteral("s1"));
    QCOMPARE(harness.service->snapshot().sourceId.value_or(QString()), QStringLiteral("s1"));
    harness.service->detach();
    QCOMPARE(harness.source.closeCount, 0);
}

void TestAutotest::serviceOpenOwnsAndCloses()
{
    ServiceHarness harness;
    const QString sessionId =
        harness.service->openSerial(QStringLiteral("sim://echo"), 9600, QStringLiteral("板子"));
    QCOMPARE(sessionId, QStringLiteral("owned"));
    QCOMPARE(harness.source.lastEndpoint, QStringLiteral("sim://echo"));
    harness.service->detach();
    QCOMPARE(harness.source.closeCount, 1);
}

void TestAutotest::serviceAttachRejectsUnknownAndClosed()
{
    {
        ServiceHarness harness;
        try {
            harness.service->attach(QStringLiteral("ghost"));
            QFAIL("unknown session accepted");
        } catch (const RunError &error) {
            QVERIFY(textOf(error).contains(QStringLiteral("请先选择")));
        }
    }
    {
        ServiceHarness harness;
        harness.source.sessionList.clear();
        harness.source.addSession(QStringLiteral("s1"), QStringLiteral("正在打开"), false);
        try {
            harness.service->attach(QStringLiteral("s1"));
            QFAIL("closed session accepted");
        } catch (const RunError &error) {
            QVERIFY(textOf(error).contains(QStringLiteral("不是打开状态")));
        }
    }
}

void TestAutotest::serviceStartValidatesSynchronously()
{
    ServiceHarness harness;
    harness.service->attach(QStringLiteral("s1"));
    try {
        harness.service->start(QStringLiteral("{not json"), 1, true);
        QFAIL("bad plan accepted");
    } catch (const PlanError &) {
    }
    try {
        harness.service->start(
            QStringLiteral(R"JSON({"steps":[{"send":"AT"}]})JSON"), 0, true);
        QFAIL("bad repeat accepted");
    } catch (const RunError &error) {
        QVERIFY(textOf(error).contains(QStringLiteral("重复次数")));
    }
    {
        ServiceHarness noSource;
        try {
            noSource.service->start(
                QStringLiteral(R"JSON({"steps":[{"send":"AT"}]})JSON"), 1, true);
            QFAIL("run without a source accepted");
        } catch (const RunError &error) {
            QVERIFY(textOf(error).contains(QStringLiteral("请先选择")));
        }
    }
}

void TestAutotest::serviceRunPasses()
{
    ServiceHarness harness;
    harness.source.onSend = [&harness](const QByteArray &) {
        harness.source.emitChunk(QByteArrayLiteral("OK"));
    };
    harness.service->attach(QStringLiteral("s1"));
    harness.service->start(
        QStringLiteral(R"JSON({"name":"p","steps":[{"name":"s","send":"AT","expect":"OK","timeout_ms":200}]})JSON"),
        1, true);
    QVERIFY(waitService(harness.service.get(), RunState::Finished));
    QCOMPARE(int(harness.service->results().size()), 1);
    QCOMPARE(harness.service->results().at(0).verdict, Verdict::Pass);
    QCOMPARE(harness.service->snapshot().passed, 1);
}

void TestAutotest::serviceDetachRefusedWhileRunningThenForce()
{
    ServiceHarness harness;
    harness.service->attach(QStringLiteral("s1"));
    harness.service->start(
        QStringLiteral(R"JSON({"steps":[{"send":"AT","expect":"NEVER","timeout_ms":5000}]})JSON"),
        1, true);
    QVERIFY(waitService(harness.service.get(), RunState::Running));
    try {
        harness.service->detach();
        QFAIL("detach while running accepted");
    } catch (const RunError &error) {
        QVERIFY(textOf(error).contains(QStringLiteral("正在运行")));
    }
    harness.service->detach(true);
    QVERIFY(!harness.service->snapshot().sourceId.has_value());
}

void TestAutotest::serviceShutdownIsIdempotent()
{
    ServiceHarness harness;
    harness.service->openSerial(QStringLiteral("sim://echo"));
    QCOMPARE(harness.source.listeners.size(), 1);
    harness.service->shutdown();
    harness.service->shutdown();
    QCOMPARE(harness.source.closeCount, 1);
    QVERIFY(harness.source.listeners.isEmpty());
}

void TestAutotest::realSerialSourceRunsEchoPlan()
{
    QTemporaryDir dir;
    egt::serial::SerialService serial(dir.path());
    SerialSourceAdapter adapter(&serial);
    const QString sessionsRoot = QDir(dir.path()).filePath(QStringLiteral("sessions"));
    AutotestService service(&adapter, [sessionsRoot]() {
        return std::make_unique<ReportWriter>(sessionsRoot);
    });
    const QString sessionId = service.openSerial(QStringLiteral("sim://echo"), 115200);
    QVERIFY(!sessionId.isEmpty());
    QTRY_VERIFY_WITH_TIMEOUT(
        serial.session(sessionId).has_value()
            && serial.session(sessionId)->state == egt::serial::SessionState::Open,
        3000);
    service.start(
        QStringLiteral(R"JSON({"name":"echo","steps":[{"send":"ping\r\n","expect":"ping","timeout_ms":1500}]})JSON"),
        1, true);
    QTRY_VERIFY_WITH_TIMEOUT(service.snapshot().state == RunState::Finished
                                 || service.snapshot().state == RunState::Error
                                 || service.snapshot().state == RunState::Stopped,
                             6000);
    const RunSnapshot snapshot = service.snapshot();
    QVERIFY2(snapshot.state == RunState::Finished,
             qPrintable(QStringLiteral("state=%1 error=%2")
                            .arg(static_cast<int>(snapshot.state))
                            .arg(snapshot.error.value_or(QStringLiteral("none")))));
    QCOMPARE(snapshot.passed, 1);
    QCOMPARE(snapshot.failed, 0);
    service.shutdown();
    adapter.shutdown();
    serial.shutdown();
}

// ----------------------------------------------------------------- GUI tests

void TestAutotest::paneDefaultsAndValidation()
{
    FakeApi api;
    AutotestPane pane(&api);
    QVERIFY(pane.planEdit->toPlainText().contains(QStringLiteral("示例产测")));
    QCOMPARE(pane.repeatSpin->value(), 1);
    QVERIFY(pane.stopOnFailCheck->isChecked());
    QVERIFY(pane.startButton->isEnabled());
    QVERIFY(!pane.stopButton->isEnabled());

    pane.validateButton->click();
    QVERIFY(pane.planStatus->text().contains(QStringLiteral("✓")));
    QCOMPARE(pane.errorLabel->text(), QString());

    pane.planEdit->setPlainText(QStringLiteral("not json"));
    pane.validateButton->click();
    QVERIFY(pane.planStatus->text().contains(QStringLiteral("计划无效")));
    QVERIFY(pane.errorLabel->text().contains(QStringLiteral("计划无效")));
}

void TestAutotest::paneSnapshotEnablesControls()
{
    FakeApi api;
    AutotestPane pane(&api);
    RunSnapshot snapshot;
    snapshot.state = RunState::Running;
    snapshot.startedNs = 1;
    snapshot.iteration = 1;
    snapshot.totalIterations = 2;
    snapshot.stepIndex = 1;
    snapshot.totalSteps = 3;
    snapshot.currentStep = QStringLiteral("握手");
    snapshot.passed = 1;
    snapshot.reportDir = QStringLiteral("/tmp/report");
    pane.applySnapshot(snapshot);
    QVERIFY(!pane.startButton->isEnabled());
    QVERIFY(pane.stopButton->isEnabled());
    QVERIFY(pane.planEdit->isReadOnly());
    QVERIFY(pane.runStatus->text().contains(QStringLiteral("轮次 1/2")));
    QVERIFY(pane.runStatus->text().contains(QStringLiteral("步骤 2/3")));
    QVERIFY(pane.runStatus->text().contains(QStringLiteral("握手")));
    QVERIFY(pane.summaryLabel->text().contains(QStringLiteral("通过 1")));
    QVERIFY(pane.reportLabel->text().contains(QStringLiteral("/tmp/report")));
    QVERIFY(pane.openReportButton->isEnabled());

    snapshot.state = RunState::Finished;
    snapshot.error = QStringLiteral("出错了");
    pane.applySnapshot(snapshot);
    QVERIFY(pane.startButton->isEnabled());
    QVERIFY(!pane.stopButton->isEnabled());
    QVERIFY(!pane.planEdit->isReadOnly());
    QCOMPARE(pane.errorLabel->text(), QStringLiteral("出错了"));
}

void TestAutotest::paneResultsAndTranscript()
{
    FakeApi api;
    AutotestPane pane(&api);
    StepResult result;
    result.iteration = 1;
    result.index = 0;
    result.name = QStringLiteral("读");
    result.verdict = Verdict::Pass;
    result.elapsedMs = 12;
    result.sent = QByteArrayLiteral("AT");
    result.received = QByteArrayLiteral("OK");
    result.path = QStringLiteral("2.then.1");
    pane.applyResult(result);
    QCOMPARE(pane.resultTable->rowCount(), 1);
    QVERIFY(pane.resultTable->item(0, 1)->text().contains(QStringLiteral("2.then.1")));
    QCOMPARE(pane.resultTable->item(0, 2)->text(), QStringLiteral("PASS"));
    QCOMPARE(pane.resultTable->item(0, 4)->text(), QStringLiteral("41 54"));

    pane.applyTranscript(TranscriptEntry{1700000000000000000LL, SerialDirection::Tx,
                                         QByteArrayLiteral("AT")});
    QVERIFY(pane.transcriptView->toPlainText().contains(QStringLiteral("TX 41 54")));

    pane.showOverflow(3);
    QVERIFY(pane.errorLabel->text().contains(QStringLiteral("丢失 3 条")));
    pane.clearRunView();
    QCOMPARE(pane.resultTable->rowCount(), 0);
    QVERIFY(pane.transcriptView->toPlainText().isEmpty());
}

void TestAutotest::paneBoundsTable()
{
    FakeApi api;
    AutotestPane pane(&api);
    for (int i = 0; i < 5005; ++i) {
        StepResult result;
        result.iteration = i;
        result.name = QStringLiteral("s");
        result.verdict = Verdict::Pass;
        pane.applyResult(result);
    }
    QCOMPARE(pane.resultTable->rowCount(), 5000);
    QCOMPARE(pane.resultTable->item(0, 0)->text(), QStringLiteral("5"));
}

void TestAutotest::paneStartAndLoadSave()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString loadPath = temp.filePath(QStringLiteral("in.json"));
    const QString savePath = temp.filePath(QStringLiteral("out.json"));
    {
        QFile file(loadPath);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QByteArrayLiteral(R"JSON({"steps":[{"send":"LOAD"}]})JSON"));
    }
    FakeApi api;
    AutotestPane pane(&api, nullptr,
                      [loadPath]() { return loadPath; },
                      [savePath]() { return savePath; });
    pane.loadButton->click();
    QVERIFY(pane.planEdit->toPlainText().contains(QStringLiteral("LOAD")));
    QVERIFY(pane.planStatus->text().contains(QStringLiteral("已加载")));

    pane.planEdit->setPlainText(QStringLiteral(R"JSON({"steps":[{"send":"SAVE"}]})JSON"));
    pane.saveButton->click();
    QFile saved(savePath);
    QVERIFY(saved.open(QIODevice::ReadOnly));
    QVERIFY(QString::fromUtf8(saved.readAll()).contains(QStringLiteral("SAVE")));

    pane.planEdit->setPlainText(QStringLiteral(R"JSON({"steps":[{"send":"AT"}]})JSON"));
    pane.repeatSpin->setValue(2);
    pane.stopOnFailCheck->setChecked(false);
    pane.startButton->click();
    QCOMPARE(api.startCalls, 1);
    QCOMPARE(api.lastRepeat, 2);
    QVERIFY(!api.lastStopOnFail);
}

void TestAutotest::paneStartFailureIsShown()
{
    FakeApi api;
    api.throwOnStart = true;
    AutotestPane pane(&api);
    pane.startButton->click();
    QVERIFY(pane.errorLabel->text().contains(QStringLiteral("无法开始产测")));
}

void TestAutotest::openDialogCollectsEndpoint()
{
    OpenSerialDialog dialog;
    QCOMPARE(dialog.baudrate(), 115200);
    QVERIFY(dialog.warningLabel->text().contains(QStringLiteral("DTR")));
    QVERIFY(dialog.warningLabel->text().contains(QStringLiteral("RTS")));
    dialog.endpointEdit->setText(QStringLiteral("sim://echo"));
    dialog.baudCombo->setCurrentText(QStringLiteral("9600"));
    dialog.labelEdit->setText(QStringLiteral("板子"));
    QCOMPARE(dialog.endpoint(), QStringLiteral("sim://echo"));
    QCOMPARE(dialog.baudrate(), 9600);
    QCOMPARE(dialog.label(), QStringLiteral("板子"));
}

void TestAutotest::flowEditorTreeAndEdit()
{
    const QString planText =
        QStringLiteral(R"JSON({"name":"p","steps":[{"name":"a","send":"READ","expect":"(\\d+)","save":"x","save_regex":"(\\d+)","save_int":"u8"},{"type":"if","name":"c","condition":{"var":"x","op":"==","value":1},"then":[{"send":"A"}],"else":[{"send":"B"}]},{"type":"repeat","name":"r","times":2,"steps":[{"send":"C"}]}]})JSON");
    FlowEditorDialog dialog(planText);
    QCOMPARE(dialog.tree->topLevelItemCount(), 3);
    QTreeWidgetItem *ifItem = dialog.tree->topLevelItem(1);
    QCOMPARE(ifItem->childCount(), 2);
    QCOMPARE(ifItem->child(0)->childCount(), 1);
    QTreeWidgetItem *repeatItem = dialog.tree->topLevelItem(2);
    QCOMPARE(repeatItem->childCount(), 1);
    QCOMPARE(repeatItem->child(0)->childCount(), 1);

    dialog.tree->setCurrentItem(dialog.tree->topLevelItem(0));
    auto *nameEdit = qobject_cast<QLineEdit *>(dialog.field(QStringLiteral("name")));
    QVERIFY(nameEdit != nullptr);
    nameEdit->setText(QStringLiteral("改名"));
    dialog.accept();
    QVERIFY(!dialog.planText().isEmpty());
    const TestPlan edited = parsePlan(dialog.planText());
    QCOMPARE(edited.steps.at(0).name, QStringLiteral("改名"));
}

void TestAutotest::flowEditorStructureActions()
{
    {
        FlowEditorDialog dialog(
            QStringLiteral(R"JSON({"steps":[{"name":"a","send":"A"},{"name":"b","send":"B"}]})JSON"));
        dialog.tree->setCurrentItem(dialog.tree->topLevelItem(0));
        dialog.downButton->click();
        dialog.accept();
        const TestPlan plan = parsePlan(dialog.planText());
        QCOMPARE(plan.steps.at(0).send.value_or(QByteArray()), QByteArrayLiteral("B"));
    }
    {
        FlowEditorDialog dialog(
            QStringLiteral(R"JSON({"steps":[{"name":"a","send":"A"},{"name":"b","send":"B"}]})JSON"));
        dialog.tree->setCurrentItem(dialog.tree->topLevelItem(0));
        dialog.deleteButton->click();
        dialog.accept();
        const TestPlan plan = parsePlan(dialog.planText());
        QCOMPARE(int(plan.steps.size()), 1);
        QCOMPARE(plan.steps.at(0).send.value_or(QByteArray()), QByteArrayLiteral("B"));
    }
    {
        FlowEditorDialog dialog(
            QStringLiteral(R"JSON({"steps":[{"name":"a","send":"READ","expect":"(\\d+)","save":"x","save_regex":"(\\d+)","save_int":"u8"},{"type":"if","name":"c","condition":{"var":"x","op":"==","value":1},"then":[{"send":"A"}],"else":[{"send":"B"}]}]})JSON"));
        QTreeWidgetItem *ifItem = dialog.tree->topLevelItem(1);
        dialog.tree->setCurrentItem(ifItem->child(0));
        dialog.addActionButton->click();
        dialog.accept();
        const TestPlan plan = parsePlan(dialog.planText());
        QCOMPARE(plan.steps.at(1).kind, Step::Kind::If);
        QCOMPARE(int(plan.steps.at(1).thenSteps.size()), 2);
        QCOMPARE(plan.steps.at(1).thenSteps.at(1).name, QStringLiteral("新步骤"));
    }
    {
        FlowEditorDialog dialog(QStringLiteral(R"JSON({"steps":[{"name":"a","send":"A"}]})JSON"));
        dialog.tree->setCurrentItem(dialog.tree->topLevelItem(0));
        dialog.addRepeatButton->click();
        QTreeWidgetItem *repeatItem = dialog.tree->topLevelItem(1);
        dialog.tree->setCurrentItem(repeatItem->child(0));
        dialog.addActionButton->click();
        dialog.accept();
        const TestPlan plan = parsePlan(dialog.planText());
        QCOMPARE(plan.steps.at(1).kind, Step::Kind::Repeat);
        QCOMPARE(plan.steps.at(1).name, QStringLiteral("新循环"));
        QCOMPARE(int(plan.steps.at(1).steps.size()), 1);
    }
}

void TestAutotest::flowEditorRejectsInvalidPlan()
{
    FlowEditorDialog dialog(
        QStringLiteral(R"JSON({"steps":[{"name":"a","send":"{{missing}}"}]})JSON"));
    QString warning;
    dialog.setWarningHandler([&warning](const QString &message) { warning = message; });
    dialog.accept();
    QVERIFY(!warning.isEmpty());
    QVERIFY(warning.contains(QStringLiteral("未定义")));
    QVERIFY(dialog.planText().isEmpty());
}

void TestAutotest::moduleActivationOpensNoPort()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    FakeRawSource source;
    source.addSession(QStringLiteral("s1"), QStringLiteral("sim://echo"), true);
    FakeHost host;
    host.workspacePath = temp.path();
    host.registry.add<egt::IRawSource>(
        std::shared_ptr<egt::IRawSource>(&source, [](egt::IRawSource *) {}));

    const std::unique_ptr<egt::IToolModule> module = egt::createAutotestModule();
    module->activate(host);
    QCOMPARE(host.panes.size(), 1);
    QCOMPARE(source.openCount, 0);
    QCOMPARE(source.subscribeCount, 1);
    QVERIFY(!host.errors.size());

    module->deactivate();
    module->deactivate();
    QCOMPARE(source.unsubscribeCount, 1);
    QVERIFY(source.listeners.isEmpty());
    QCOMPARE(source.openCount, 0);
}

void TestAutotest::moduleWithoutSourceReportsError()
{
    FakeHost host;
    QTemporaryDir temp;
    host.workspacePath = temp.path();
    const std::unique_ptr<egt::IToolModule> module = egt::createAutotestModule();
    module->activate(host);
    QVERIFY(host.panes.isEmpty());
    QCOMPARE(host.errors.size(), 1);
    QVERIFY(host.errors.first().contains(QStringLiteral("串口服务不可用")));
    module->deactivate();
}

QTEST_MAIN(TestAutotest)
#include "tst_autotest.moc"
