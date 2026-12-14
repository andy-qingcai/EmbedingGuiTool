#include "core/Settings.h"
#include "platform/ServiceRegistry.h"
#include "platform/ToolModule.h"
#include "tools/probe/application/ProbeService.h"
#include "tools/probe/domain/ProbeCommand.h"
#include "tools/probe/domain/ProbeTypes.h"
#include "tools/probe/infrastructure/BoundedOutput.h"
#include "tools/probe/infrastructure/ProbeLogFile.h"
#include "tools/probe/infrastructure/QProcessProbeRuntime.h"
#include "tools/probe/module.h"
#include "tools/probe/presentation/ProbePane.h"

#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QtTest>

#include <functional>
#include <memory>
#include <stdexcept>

using namespace egt::probe;

namespace {

bool writeFile(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    return file.write(bytes) == bytes.size();
}

bool makeExecutable(const QString &path)
{
    const QFileDevice::Permissions permissions = QFileDevice::ReadOwner | QFileDevice::WriteOwner
        | QFileDevice::ExeOwner | QFileDevice::ReadGroup | QFileDevice::ExeGroup
        | QFileDevice::ReadOther | QFileDevice::ExeOther;
    return QFile::setPermissions(path, permissions);
}

QString makeScript(const QString &directory, const QString &name, const QByteArray &body)
{
    const QString path = QDir(directory).filePath(name);
    if (!writeFile(path, body) || !makeExecutable(path)) {
        return {};
    }
    return path;
}

QString makeImage(const QString &directory, const QString &name = QStringLiteral("image.elf"))
{
    const QString path = QDir(directory).filePath(name);
    if (!writeFile(path, QByteArray("synthetic image\n", 16))) {
        return {};
    }
    return path;
}

bool waitUntil(const std::function<bool()> &predicate, int timeoutMs = 5000)
{
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    return predicate();
}

QString thrownMessage(const std::function<void()> &action)
{
    try {
        action();
    } catch (const std::runtime_error &error) {
        return QString::fromUtf8(error.what());
    } catch (...) {
        return QStringLiteral("<non-std exception>");
    }
    return {};
}

class RecordingListener final : public ProbeListener {
public:
    void onSnapshot(const ProbeSnapshot &snapshot) override { snapshots.append(snapshot); }
    void onLog(const ProbeLogEvent &event) override { logs.append(event); }

    void clear()
    {
        snapshots.clear();
        logs.clear();
    }

    QVector<ProbeSnapshot> snapshots;
    QVector<ProbeLogEvent> logs;
};

class RecordingRuntimeListener final : public ProbeRuntimeListener {
public:
    void onRuntimeEvent(const ProbeRuntimeEvent &event) override { events.append(event); }

    bool has(ProbeRuntimeEvent::Kind kind) const
    {
        for (const ProbeRuntimeEvent &event : events) {
            if (event.kind == kind) {
                return true;
            }
        }
        return false;
    }

    int count(ProbeRuntimeEvent::Kind kind) const
    {
        int total = 0;
        for (const ProbeRuntimeEvent &event : events) {
            if (event.kind == kind) {
                ++total;
            }
        }
        return total;
    }

    QVector<ProbeRuntimeEvent> events;
};

class FakeProbeApi final : public ProbeApi {
public:
    void startServer(const ProbeConfig &config) override
    {
        ++starts;
        lastServer = config;
        if (throwOnStart) {
            throw std::runtime_error("模拟启动失败");
        }
    }
    void stopServer() override { ++stops; }
    void flash(const ProbeConfig &config) override
    {
        ++flashes;
        lastFlash = config;
    }

    ProbeSnapshot snapshot() const override { return current; }
    void subscribe(ProbeListener *listener) override { listeners.append(listener); }
    void unsubscribe(ProbeListener *listener) override { listeners.removeAll(listener); }
    void shutdown(int) override {}

    ProbeSnapshot current;
    int starts = 0;
    int stops = 0;
    int flashes = 0;
    bool throwOnStart = false;
    ProbeConfig lastServer;
    ProbeConfig lastFlash;
    QVector<ProbeListener *> listeners;
};

class FakeHost final : public egt::IToolHost {
public:
    void addPane(const egt::PaneSpec &pane) override { panes.append(pane); }
    void removePane(const QString &id) override { removed.append(id); }
    void setPaneTitle(const QString &, const QString &) override {}
    void reportError(const QString &message) override { errors.append(message); }
    void log(const QString &message) override { logs.append(message); }
    QString workspace() const override { return workspacePath; }
    egt::ServiceRegistry &services() override { return registry; }

    QVector<egt::PaneSpec> panes;
    QStringList removed;
    QStringList errors;
    QStringList logs;
    QString workspacePath;
    egt::ServiceRegistry registry;
};

/// Click a button in the next modal QMessageBox, retrying until it appears.
void answerMessageBoxLater(QMessageBox::StandardButton button, int attempts = 100,
                           QString *capturedText = nullptr)
{
    QTimer::singleShot(10, [button, attempts, capturedText] {
        QMessageBox *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (box == nullptr) {
            for (QWidget *widget : QApplication::topLevelWidgets()) {
                box = qobject_cast<QMessageBox *>(widget);
                if (box != nullptr) {
                    break;
                }
            }
        }
        if (box == nullptr) {
            if (attempts > 0) {
                answerMessageBoxLater(button, attempts - 1, capturedText);
            }
            return;
        }
        if (capturedText != nullptr) {
            *capturedText = box->text();
        }
        if (QAbstractButton *target = box->button(button)) {
            target->click();
        } else {
            box->reject();
        }
    });
}

} // namespace

class TestProbe : public QObject {
    Q_OBJECT

private slots:
    void backendHelpers();
    void serverCommands();
    void flashCommands();
    void validationThrowsChinese();
    void boundedOutputDropsOldest();
    void logFileCapsAndWrites();
    void runtimeServerStartStopAndLog();
    void runtimeFlashExitCodes();
    void runtimeReportsFailedToStart();
    void serviceCreatesSessionDirectoryAndManagesServer();
    void serviceRejectsFlashWhileServerRuns();
    void serviceFlashSuccessAndFailure();
    void paneDefaultsAndPersistence();
    void paneStartErrorIsShown();
    void paneFlashNeedsConfirmation();
    void paneAppliesStateAndLog();
    void moduleIdentityAndActivation();
};

void TestProbe::backendHelpers()
{
    QCOMPARE(backendId(ProbeBackend::PyOcd), QStringLiteral("pyocd"));
    QCOMPARE(backendId(ProbeBackend::OpenOcd), QStringLiteral("openocd"));
    QCOMPARE(backendDisplayName(ProbeBackend::PyOcd), QStringLiteral("pyOCD"));
    QCOMPARE(backendDisplayName(ProbeBackend::OpenOcd), QStringLiteral("OpenOCD"));
    QCOMPARE(backendFromId(QStringLiteral("OPENOCD")), ProbeBackend::OpenOcd);
    QCOMPARE(backendFromId(QStringLiteral("pyocd")), ProbeBackend::PyOcd);
    QCOMPARE(backendFromId(QStringLiteral("unknown"), ProbeBackend::OpenOcd),
             ProbeBackend::OpenOcd);
    QCOMPARE(defaultExecutable(ProbeBackend::PyOcd), QStringLiteral("pyocd"));
    QCOMPARE(defaultExecutable(ProbeBackend::OpenOcd), QStringLiteral("openocd"));
}

void TestProbe::serverCommands()
{
    ProbeConfig config;
    config.executable = QStringLiteral("pyocd");
    config.target = QStringLiteral("rp2040");
    config.gdbPort = 3333;

    const ProbeCommand pyocd = buildServerCommand(config);
    QCOMPARE(pyocd.program, QStringLiteral("pyocd"));
    QCOMPARE(pyocd.arguments,
             QStringList({QStringLiteral("gdbserver"), QStringLiteral("--target"),
                          QStringLiteral("rp2040"), QStringLiteral("--port"),
                          QStringLiteral("3333")}));
    QVERIFY(pyocd.displayText().startsWith(QStringLiteral("pyocd gdbserver")));

    config.backend = ProbeBackend::OpenOcd;
    config.executable = QStringLiteral("openocd");
    config.openocdConfig = QStringLiteral("board/rp2040.cfg");
    config.gdbPort = 3334;
    const ProbeCommand openocd = buildServerCommand(config);
    QCOMPARE(openocd.program, QStringLiteral("openocd"));
    QCOMPARE(openocd.arguments,
             QStringList({QStringLiteral("-f"), QStringLiteral("board/rp2040.cfg"),
                          QStringLiteral("-c"), QStringLiteral("gdb_port 3334")}));

    // A target with spaces stays one argument; there is no shell string.
    ProbeConfig spaced;
    spaced.executable = QStringLiteral("/opt/my tools/pyocd");
    spaced.target = QStringLiteral("my board");
    const ProbeCommand spacedCommand = buildServerCommand(spaced);
    QCOMPARE(spacedCommand.program, QStringLiteral("/opt/my tools/pyocd"));
    QCOMPARE(spacedCommand.arguments.at(2), QStringLiteral("my board"));
}

void TestProbe::flashCommands()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString image = makeImage(dir.path());
    QVERIFY(!image.isEmpty());

    ProbeConfig config;
    config.executable = QStringLiteral("pyocd");
    config.target = QStringLiteral("rp2040");
    config.image = image;
    const ProbeCommand pyocd = buildFlashCommand(config);
    QCOMPARE(pyocd.arguments,
             QStringList({QStringLiteral("flash"), QStringLiteral("--target"),
                          QStringLiteral("rp2040"), image}));

    config.backend = ProbeBackend::OpenOcd;
    config.executable = QStringLiteral("openocd");
    config.openocdConfig = QStringLiteral("board/rp2040.cfg");
    const ProbeCommand openocd = buildFlashCommand(config);
    QCOMPARE(openocd.arguments.at(0), QStringLiteral("-f"));
    QCOMPARE(openocd.arguments.at(1), QStringLiteral("board/rp2040.cfg"));
    QCOMPARE(openocd.arguments.at(2), QStringLiteral("-c"));
    QCOMPARE(openocd.arguments.at(3),
             QStringLiteral("program %1 verify reset exit").arg(image));
}

void TestProbe::validationThrowsChinese()
{
    ProbeConfig config;
    QVERIFY(thrownMessage([&] { buildServerCommand(config); })
                .contains(QStringLiteral("可执行文件")));

    config.executable = QStringLiteral("pyocd");
    QVERIFY(thrownMessage([&] { buildServerCommand(config); })
                .contains(QStringLiteral("目标")));

    config.target = QStringLiteral("rp2040");
    config.gdbPort = 0;
    QVERIFY(thrownMessage([&] { buildServerCommand(config); })
                .contains(QStringLiteral("端口")));
    config.gdbPort = 65536;
    QVERIFY(thrownMessage([&] { buildServerCommand(config); })
                .contains(QStringLiteral("端口")));
    config.gdbPort = 3333;
    QVERIFY(validateServerConfig(config).isEmpty());

    config.backend = ProbeBackend::OpenOcd;
    config.openocdConfig.clear();
    QVERIFY(thrownMessage([&] { buildServerCommand(config); })
                .contains(QStringLiteral("配置文件")));
    config.openocdConfig = QStringLiteral("board/rp2040.cfg");
    QVERIFY(validateServerConfig(config).isEmpty());

    config.backend = ProbeBackend::PyOcd;
    QVERIFY(thrownMessage([&] { buildFlashCommand(config); })
                .contains(QStringLiteral("镜像")));
    config.image = QStringLiteral("/definitely/not/a/real/image.elf");
    QVERIFY(thrownMessage([&] { buildFlashCommand(config); })
                .contains(QStringLiteral("不存在")));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    config.image = makeImage(dir.path());
    QVERIFY(validateFlashConfig(config).isEmpty());
    QVERIFY(!buildFlashCommand(config).arguments.isEmpty());
}

void TestProbe::boundedOutputDropsOldest()
{
    BoundedOutput output(3, 1024);
    for (int index = 1; index <= 5; ++index) {
        output.appendLine(QStringLiteral("line%1").arg(index));
    }
    QCOMPARE(output.lines(),
             QStringList({QStringLiteral("line3"), QStringLiteral("line4"),
                          QStringLiteral("line5")}));
    QCOMPARE(output.droppedLines(), 2);
    QCOMPARE(output.lineCount(), 3);

    BoundedOutput bytes(100, 5);
    bytes.appendLine(QStringLiteral("abcd"));
    bytes.appendLine(QStringLiteral("ef"));
    QCOMPARE(bytes.lines(), QStringList({QStringLiteral("ef")}));
    QCOMPARE(bytes.droppedLines(), 1);
    QCOMPARE(bytes.byteCount(), qint64(2));
}

void TestProbe::logFileCapsAndWrites()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = QDir(dir.path()).filePath(QStringLiteral("server.log"));
    ProbeLogFile log;
    QString error;
    QVERIFY2(log.open(path, QStringLiteral("header line"), &error), qPrintable(error));
    log.writeLine(QStringLiteral("info"), QStringLiteral("first"));
    log.writeLine(QStringLiteral("error"), QStringLiteral("second"));
    QVERIFY(log.bytesWritten() > 0);
    log.close();
    QVERIFY(!log.isOpen());

    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QString text = QString::fromUtf8(file.readAll());
    QVERIFY(text.contains(QStringLiteral("header line")));
    QVERIFY(text.contains(QStringLiteral("[info] first")));
    QVERIFY(text.contains(QStringLiteral("[error] second")));

    ProbeLogFile capped(120);
    const QString cappedPath = QDir(dir.path()).filePath(QStringLiteral("capped.log"));
    QVERIFY(capped.open(cappedPath, QStringLiteral("header")));
    for (int index = 0; index < 50; ++index) {
        capped.writeLine(QStringLiteral("info"),
                         QStringLiteral("012345678901234567890123456789"));
    }
    capped.close();
    QVERIFY(capped.truncated());
    QVERIFY(QFileInfo(cappedPath).size() < 400);
    QFile cappedFile(cappedPath);
    QVERIFY(cappedFile.open(QIODevice::ReadOnly));
    QVERIFY(QString::fromUtf8(cappedFile.readAll()).contains(QStringLiteral("日志超过上限")));
}

void TestProbe::runtimeServerStartStopAndLog()
{
#ifdef Q_OS_WIN
    QSKIP("probe runtime tests use POSIX shell fake backends");
#endif
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString script = makeScript(
        dir.path(), QStringLiteral("fake-server.sh"),
        QByteArray("#!/bin/sh\n"
                   "printf 'server args: %s\\n' \"$*\"\n"
                   "trap 'exit 0' TERM INT\n"
                   "while true; do sleep 0.05; done\n"));
    QVERIFY(!script.isEmpty());
    const QString logPath = QDir(dir.path()).filePath(QStringLiteral("server.log"));

    QProcessProbeRuntime runtime;
    RecordingRuntimeListener listener;
    runtime.setListener(&listener);
    runtime.startServer(script,
                        {QStringLiteral("gdbserver"), QStringLiteral("--target"),
                         QStringLiteral("rp2040"), QStringLiteral("--port"),
                         QStringLiteral("3333")},
                        logPath);
    QVERIFY(waitUntil([&] { return listener.has(ProbeRuntimeEvent::Kind::ServerStarted); }));
    QVERIFY(waitUntil([&] {
        for (const ProbeRuntimeEvent &event : listener.events) {
            if (event.kind == ProbeRuntimeEvent::Kind::Log
                && event.message.contains(QStringLiteral("server args: gdbserver --target rp2040"))) {
                return true;
            }
        }
        return false;
    }));
    QVERIFY(runtime.serverRunning());
    const QString logBeforeStop = [&] {
        QFile file(logPath);
        return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
    }();
    QVERIFY(logBeforeStop.contains(QStringLiteral("server args: gdbserver")));

    runtime.stopServer();
    QVERIFY(waitUntil([&] { return listener.has(ProbeRuntimeEvent::Kind::ServerStopped); }));
    QVERIFY(waitUntil([&] { return !runtime.serverRunning(); }));
    const ProbeRuntimeEvent stopped = [&] {
        for (const ProbeRuntimeEvent &event : listener.events) {
            if (event.kind == ProbeRuntimeEvent::Kind::ServerStopped) {
                return event;
            }
        }
        return ProbeRuntimeEvent{};
    }();
    QCOMPARE(stopped.result.exitCode, 0);
    QVERIFY(QFileInfo::exists(logPath));
}

void TestProbe::runtimeFlashExitCodes()
{
#ifdef Q_OS_WIN
    QSKIP("probe runtime tests use POSIX shell fake backends");
#endif
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString image = makeImage(dir.path());
    QVERIFY(!image.isEmpty());
    const QString okScript = makeScript(
        dir.path(), QStringLiteral("fake-flash-ok.sh"),
        QByteArray("#!/bin/sh\n"
                   "printf 'flash args: %s\\n' \"$*\"\n"
                   "echo 'flash ok'\n"
                   "exit 0\n"));
    const QString failScript = makeScript(
        dir.path(), QStringLiteral("fake-flash-fail.sh"),
        QByteArray("#!/bin/sh\n"
                   "printf 'flash args: %s\\n' \"$*\"\n"
                   "echo 'flash failure detail'\n"
                   "exit 7\n"));
    QVERIFY(!okScript.isEmpty());
    QVERIFY(!failScript.isEmpty());

    QProcessProbeRuntime runtime;
    RecordingRuntimeListener listener;
    runtime.setListener(&listener);

    const QString okLog = QDir(dir.path()).filePath(QStringLiteral("flash-ok.log"));
    runtime.startFlash(okScript,
                       {QStringLiteral("flash"), QStringLiteral("--target"),
                        QStringLiteral("rp2040"), image},
                       okLog);
    QVERIFY(waitUntil([&] { return listener.has(ProbeRuntimeEvent::Kind::FlashFinished); }));
    ProbeRuntimeEvent event = listener.events.last();
    QVERIFY(event.kind == ProbeRuntimeEvent::Kind::FlashFinished);
    QVERIFY(event.result.ok);
    QCOMPARE(event.result.exitCode, 0);
    QVERIFY(event.result.status == ProbeExitStatus::Normal);
    QVERIFY(QFileInfo::exists(okLog));

    listener.events.clear();
    const QString failLog = QDir(dir.path()).filePath(QStringLiteral("flash-fail.log"));
    runtime.startFlash(failScript,
                       {QStringLiteral("flash"), QStringLiteral("--target"),
                        QStringLiteral("rp2040"), image},
                       failLog);
    QVERIFY(waitUntil([&] { return listener.has(ProbeRuntimeEvent::Kind::FlashFinished); }));
    event = listener.events.last();
    QVERIFY(!event.result.ok);
    QCOMPARE(event.result.exitCode, 7);
    QVERIFY(event.result.summary.contains(QStringLiteral("flash failure detail")));
    QVERIFY(QFileInfo::exists(failLog));
    QFile logFile(failLog);
    QVERIFY(logFile.open(QIODevice::ReadOnly));
    QVERIFY(QString::fromUtf8(logFile.readAll()).contains(QStringLiteral("flash args: flash")));
}

void TestProbe::runtimeReportsFailedToStart()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString missing = QDir(dir.path()).filePath(QStringLiteral("does-not-exist"));
    const QString logPath = QDir(dir.path()).filePath(QStringLiteral("missing.log"));

    QProcessProbeRuntime runtime;
    RecordingRuntimeListener listener;
    runtime.setListener(&listener);
    runtime.startFlash(missing, {QStringLiteral("flash")}, logPath);
    QVERIFY(waitUntil([&] {
        return listener.has(ProbeRuntimeEvent::Kind::FlashFinished);
    }));
    const ProbeRuntimeEvent flash = listener.events.last();
    QVERIFY(flash.result.status == ProbeExitStatus::FailedToStart);
    QVERIFY(!flash.result.ok);
    QVERIFY(!flash.result.summary.isEmpty());

    listener.events.clear();
    runtime.startServer(missing, {QStringLiteral("gdbserver")}, logPath);
    QVERIFY(waitUntil([&] {
        return listener.has(ProbeRuntimeEvent::Kind::ServerFailed);
    }));
    const ProbeRuntimeEvent server = listener.events.last();
    QVERIFY(server.kind == ProbeRuntimeEvent::Kind::ServerFailed);
    QVERIFY(server.result.status == ProbeExitStatus::FailedToStart);
    QVERIFY(server.message.contains(QStringLiteral("启动失败")));
}

void TestProbe::serviceCreatesSessionDirectoryAndManagesServer()
{
#ifdef Q_OS_WIN
    QSKIP("probe runtime tests use POSIX shell fake backends");
#endif
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    const QString script = makeScript(
        workspace.path(), QStringLiteral("fake-server.sh"),
        QByteArray("#!/bin/sh\n"
                   "printf 'server args: %s\\n' \"$*\"\n"
                   "trap 'exit 0' TERM INT\n"
                   "while true; do sleep 0.05; done\n"));
    QVERIFY(!script.isEmpty());

    auto runtime = std::make_shared<QProcessProbeRuntime>();
    ProbeService service(runtime, workspace.path());
    RecordingListener listener;
    service.subscribe(&listener);

    // Construction creates no session directory.
    QVERIFY(!QDir(QDir(workspace.path()).filePath(QStringLiteral("sessions"))).exists());

    ProbeConfig config;
    config.executable = script;
    config.target = QStringLiteral("rp2040");
    config.gdbPort = 3333;
    service.startServer(config);

    QVERIFY(waitUntil([&] {
        const ProbeSnapshot snapshot = service.snapshot();
        return snapshot.serverRunning && snapshot.state == ProbeState::ServerRunning;
    }));
    const ProbeSnapshot running = service.snapshot();
    QVERIFY(running.logDirectory.startsWith(
        QDir(workspace.path()).filePath(QStringLiteral("sessions/probe_"))));
    QVERIFY(QFileInfo::exists(running.serverLogPath));
    QVERIFY(QFileInfo::exists(running.logDirectory));
    QVERIFY(waitUntil([&] {
        for (const ProbeLogEvent &event : listener.logs) {
            if (event.message.contains(QStringLiteral("server args: gdbserver"))) {
                return true;
            }
        }
        return false;
    }));

    service.stopServer();
    QVERIFY(waitUntil([&] {
        const ProbeSnapshot snapshot = service.snapshot();
        return snapshot.state == ProbeState::Idle && !snapshot.serverRunning;
    }));
    service.shutdown(2000);
}

void TestProbe::serviceRejectsFlashWhileServerRuns()
{
#ifdef Q_OS_WIN
    QSKIP("probe runtime tests use POSIX shell fake backends");
#endif
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    const QString script = makeScript(
        workspace.path(), QStringLiteral("fake-server.sh"),
        QByteArray("#!/bin/sh\n"
                   "trap 'exit 0' TERM INT\n"
                   "while true; do sleep 0.05; done\n"));
    QVERIFY(!script.isEmpty());

    auto runtime = std::make_shared<QProcessProbeRuntime>();
    ProbeService service(runtime, workspace.path());
    ProbeConfig config;
    config.executable = script;
    config.target = QStringLiteral("rp2040");
    service.startServer(config);
    QVERIFY(waitUntil([&] { return service.snapshot().serverRunning; }));

    ProbeConfig flashConfig = config;
    flashConfig.image = makeImage(workspace.path());
    const QString message = thrownMessage([&] { service.flash(flashConfig); });
    QVERIFY(message.contains(QStringLiteral("先停止 GDB Server")));

    service.stopServer();
    QVERIFY(waitUntil([&] {
        return service.snapshot().state == ProbeState::Idle
            && !service.snapshot().serverRunning;
    }));
    service.shutdown(2000);
}

void TestProbe::serviceFlashSuccessAndFailure()
{
#ifdef Q_OS_WIN
    QSKIP("probe runtime tests use POSIX shell fake backends");
#endif
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    const QString okScript = makeScript(
        workspace.path(), QStringLiteral("flash-ok.sh"),
        QByteArray("#!/bin/sh\necho 'flash ok'\nexit 0\n"));
    const QString failScript = makeScript(
        workspace.path(), QStringLiteral("flash-fail.sh"),
        QByteArray("#!/bin/sh\necho 'flash failure detail'\nexit 7\n"));
    const QString image = makeImage(workspace.path());
    QVERIFY(!okScript.isEmpty());
    QVERIFY(!failScript.isEmpty());
    QVERIFY(!image.isEmpty());

    auto runtime = std::make_shared<QProcessProbeRuntime>();
    ProbeService service(runtime, workspace.path());
    ProbeConfig config;
    config.executable = okScript;
    config.target = QStringLiteral("rp2040");
    config.image = image;

    service.flash(config);
    QVERIFY(waitUntil([&] {
        const ProbeSnapshot snapshot = service.snapshot();
        return snapshot.hasFlashResult && !snapshot.flashRunning;
    }));
    ProbeSnapshot snapshot = service.snapshot();
    QVERIFY(snapshot.lastFlashOk);
    QCOMPARE(snapshot.lastExitCode, 0);
    QVERIFY(snapshot.flashLogPath.endsWith(QStringLiteral("flash.log")));
    QVERIFY(QFileInfo::exists(snapshot.flashLogPath));

    config.executable = failScript;
    service.flash(config);
    QVERIFY(waitUntil([&] {
        const ProbeSnapshot current = service.snapshot();
        return current.hasFlashResult && !current.flashRunning
            && current.state == ProbeState::Error;
    }));
    snapshot = service.snapshot();
    QVERIFY(!snapshot.lastFlashOk);
    QCOMPARE(snapshot.lastExitCode, 7);
    QVERIFY(snapshot.hasError);
    QVERIFY(snapshot.error.contains(QStringLiteral("烧录/校验失败")));
    service.shutdown(2000);
}

void TestProbe::paneDefaultsAndPersistence()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString settingsPath = QDir(dir.path()).filePath(QStringLiteral("settings.ini"));
    Settings settings(settingsPath);
    FakeProbeApi api;
    ProbePane pane(&api, &settings);

    auto *backend = pane.findChild<QComboBox *>(QStringLiteral("probe-backend"));
    auto *executable = pane.findChild<QLineEdit *>(QStringLiteral("probe-executable"));
    auto *target = pane.findChild<QLineEdit *>(QStringLiteral("probe-target"));
    auto *port = pane.findChild<QSpinBox *>(QStringLiteral("probe-gdb-port"));
    auto *start = pane.findChild<QPushButton *>(QStringLiteral("probe-start"));
    QVERIFY(backend != nullptr);
    QVERIFY(executable != nullptr);
    QVERIFY(target != nullptr);
    QVERIFY(port != nullptr);
    QVERIFY(start != nullptr);

    QCOMPARE(backend->currentIndex(), 0);
    QCOMPARE(executable->text(), QStringLiteral("pyocd"));
    QCOMPARE(port->value(), 3333);
    QVERIFY(!QFileInfo::exists(settingsPath));

    executable->setText(QStringLiteral("/tmp/fake-pyocd"));
    target->setText(QStringLiteral("rp2040"));
    port->setValue(4444);
    start->click();
    QCOMPARE(api.starts, 1);
    QCOMPARE(api.lastServer.target, QStringLiteral("rp2040"));
    QCOMPARE(api.lastServer.gdbPort, 4444);
    QCOMPARE(api.lastServer.executable, QStringLiteral("/tmp/fake-pyocd"));

    Settings stored(settingsPath);
    QCOMPARE(stored.stringValue(QStringLiteral("probe/backend")), QStringLiteral("pyocd"));
    QCOMPARE(stored.stringValue(QStringLiteral("probe/target")), QStringLiteral("rp2040"));
    QCOMPARE(stored.stringValue(QStringLiteral("probe/executable")),
             QStringLiteral("/tmp/fake-pyocd"));
    QCOMPARE(stored.intValue(QStringLiteral("probe/gdbPort")), 4444);

    // Switching backend swaps a default executable and the visible row.
    executable->setText(QStringLiteral("pyocd"));
    backend->setCurrentIndex(1);
    QCOMPARE(executable->text(), QStringLiteral("openocd"));
    auto *targetRow = pane.findChild<QWidget *>(QStringLiteral("probe-target-row"));
    auto *configRow = pane.findChild<QWidget *>(QStringLiteral("probe-config-row"));
    QVERIFY(targetRow != nullptr);
    QVERIFY(configRow != nullptr);
    QVERIFY(targetRow->isHidden());
    QVERIFY(!configRow->isHidden());
}

void TestProbe::paneStartErrorIsShown()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    Settings settings(QDir(dir.path()).filePath(QStringLiteral("settings.ini")));
    FakeProbeApi api;
    api.throwOnStart = true;
    ProbePane pane(&api, &settings);

    auto *executable = pane.findChild<QLineEdit *>(QStringLiteral("probe-executable"));
    auto *target = pane.findChild<QLineEdit *>(QStringLiteral("probe-target"));
    auto *start = pane.findChild<QPushButton *>(QStringLiteral("probe-start"));
    auto *error = pane.findChild<QLabel *>(QStringLiteral("probe-error"));
    QVERIFY(executable != nullptr);
    QVERIFY(target != nullptr);
    QVERIFY(start != nullptr);
    QVERIFY(error != nullptr);
    executable->setText(QStringLiteral("/tmp/fake-pyocd"));
    target->setText(QStringLiteral("rp2040"));

    start->click();
    QCOMPARE(api.starts, 1);
    QVERIFY(!error->isHidden());
    QVERIFY(error->text().contains(QStringLiteral("模拟启动失败")));
}

void TestProbe::paneFlashNeedsConfirmation()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString image = makeImage(dir.path());
    QVERIFY(!image.isEmpty());
    Settings settings(QDir(dir.path()).filePath(QStringLiteral("settings.ini")));
    FakeProbeApi api;
    ProbePane pane(&api, &settings,
                   [image](QWidget *) { return image; });

    auto *executable = pane.findChild<QLineEdit *>(QStringLiteral("probe-executable"));
    auto *target = pane.findChild<QLineEdit *>(QStringLiteral("probe-target"));
    auto *imageEdit = pane.findChild<QLineEdit *>(QStringLiteral("probe-image"));
    auto *browse = pane.findChild<QPushButton *>(QStringLiteral("probe-browse-image"));
    auto *flash = pane.findChild<QPushButton *>(QStringLiteral("probe-flash"));
    QVERIFY(executable != nullptr);
    QVERIFY(target != nullptr);
    QVERIFY(imageEdit != nullptr);
    QVERIFY(browse != nullptr);
    QVERIFY(flash != nullptr);

    executable->setText(QStringLiteral("/tmp/fake-pyocd"));
    target->setText(QStringLiteral("rp2040"));
    browse->click();
    QCOMPARE(imageEdit->text(), image);

    QString dialogText;
    answerMessageBoxLater(QMessageBox::No, 100, &dialogText);
    flash->click();
    QCOMPARE(api.flashes, 0);
    QVERIFY(dialogText.contains(QStringLiteral("pyOCD")));
    QVERIFY(dialogText.contains(QStringLiteral("rp2040")));
    QVERIFY(dialogText.contains(image));

    answerMessageBoxLater(QMessageBox::Yes);
    flash->click();
    QCOMPARE(api.flashes, 1);
    QCOMPARE(api.lastFlash.image, image);
    QCOMPARE(api.lastFlash.target, QStringLiteral("rp2040"));

    Settings stored(QDir(dir.path()).filePath(QStringLiteral("settings.ini")));
    QCOMPARE(stored.stringValue(QStringLiteral("probe/image")), image);
}

void TestProbe::paneAppliesStateAndLog()
{
    FakeProbeApi api;
    ProbePane pane(&api, nullptr);
    auto *start = pane.findChild<QPushButton *>(QStringLiteral("probe-start"));
    auto *stop = pane.findChild<QPushButton *>(QStringLiteral("probe-stop"));
    auto *flash = pane.findChild<QPushButton *>(QStringLiteral("probe-flash"));
    auto *status = pane.findChild<QLabel *>(QStringLiteral("probe-status"));
    auto *log = pane.findChild<QPlainTextEdit *>(QStringLiteral("probe-log"));
    QVERIFY(start != nullptr);
    QVERIFY(stop != nullptr);
    QVERIFY(flash != nullptr);
    QVERIFY(status != nullptr);
    QVERIFY(log != nullptr);
    QVERIFY(start->isEnabled());
    QVERIFY(!stop->isEnabled());

    ProbeSnapshot snapshot;
    snapshot.state = ProbeState::ServerRunning;
    snapshot.serverRunning = true;
    snapshot.logDirectory = QStringLiteral("/tmp/probe_session");
    snapshot.lastMessage = QStringLiteral("GDB Server 已启动。");
    pane.applySnapshot(snapshot);
    QVERIFY(!start->isEnabled());
    QVERIFY(stop->isEnabled());
    QVERIFY(!flash->isEnabled());
    QVERIFY(status->text().contains(QStringLiteral("运行中")));

    ProbeLogEvent event;
    event.timestampNs = QDateTime::currentMSecsSinceEpoch() * 1000000LL;
    event.level = QStringLiteral("info");
    event.message = QStringLiteral("pyocd gdbserver --target rp2040");
    pane.applyLog(event);
    QVERIFY(log->toPlainText().contains(QStringLiteral("pyocd gdbserver --target rp2040")));
    QVERIFY(log->toPlainText().contains(QStringLiteral("[信息]")));

    snapshot.state = ProbeState::Error;
    snapshot.serverRunning = false;
    snapshot.hasError = true;
    snapshot.error = QStringLiteral("GDB Server 异常退出");
    pane.applySnapshot(snapshot);
    QVERIFY(start->isEnabled());
    QVERIFY(!stop->isEnabled());
    QVERIFY(flash->isEnabled());

    pane.detachApi();
    pane.detachSettings();
    QVERIFY(!start->isEnabled());
    QVERIFY(!flash->isEnabled());
}

void TestProbe::moduleIdentityAndActivation()
{
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    const std::unique_ptr<egt::IToolModule> module = egt::createProbeModule();
    QVERIFY(module != nullptr);
    QCOMPARE(module->id(), QStringLiteral("probe"));
    QCOMPARE(module->title(), QStringLiteral("调试探针"));
    QCOMPARE(module->glyph(), QStringLiteral("探"));

    FakeHost host;
    host.workspacePath = workspace.path();
    host.registry.add<Settings>(
        std::make_shared<Settings>(QDir(workspace.path()).filePath(QStringLiteral("settings.ini"))));
    module->activate(host);
    QCOMPARE(host.panes.size(), 1);
    QCOMPARE(host.panes.at(0).id, QStringLiteral("probe.main"));
    QCOMPARE(host.panes.at(0).title, QStringLiteral("调试探针"));
    QVERIFY(host.errors.isEmpty());
    QVERIFY(!QDir(QDir(workspace.path()).filePath(QStringLiteral("sessions"))).exists());

    QWidget window;
    QWidget *pane = host.panes.at(0).create(&window);
    QVERIFY(pane != nullptr);
    QCOMPARE(pane->objectName(), QStringLiteral("probe.main"));

    module->deactivate();
    QVERIFY(host.removed.contains(QStringLiteral("probe.main")));
    QVERIFY(host.errors.isEmpty());
}

QTEST_MAIN(TestProbe)
#include "tst_probe.moc"
