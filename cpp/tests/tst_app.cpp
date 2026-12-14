#include "app/BuiltinTools.h"
#include "platform/RecordHighlighter.h"
#include "platform/StreamPause.h"
#include "shell/MainWindow.h"

#include <QDockWidget>
#include <QTemporaryDir>
#include <QtTest>

class TestApp : public QObject {
    Q_OBJECT
private slots:
    void builtinModulesActivateWithoutHardware();
};

void TestApp::builtinModulesActivateWithoutHardware()
{
    QTemporaryDir dir;
    egt::ToolRegistry tools = egt::makeBuiltinTools();
    QVERIFY(tools.size() >= 20);
    for (const QString &id : {QStringLiteral("serial"), QStringLiteral("plot"),
                              QStringLiteral("heatmap"), QStringLiteral("ppk2"),
                              QStringLiteral("debug"), QStringLiteral("blebridge"),
                              QStringLiteral("imu"), QStringLiteral("svd"),
                              QStringLiteral("qlog"), QStringLiteral("tsprof"),
                              QStringLiteral("probe"), QStringLiteral("bus"),
                              QStringLiteral("fwmerge"), QStringLiteral("modbus")}) {
        QVERIFY2(tools.find(id) != nullptr, qPrintable(id));
    }
    MainWindow window(dir.path(), tools);
    window.show();
    QVERIFY(!window.findChildren<QDockWidget *>().isEmpty());
    QVERIFY(window.services().get<egt::IRecordHighlighter>() != nullptr);
    QVERIFY(window.services().get<egt::IStreamPauseController>() != nullptr);
    window.startDemo();
    QTest::qWait(400);
    QList<QDockWidget *> sessionDocks;
    for (QDockWidget *dock : window.findChildren<QDockWidget *>()) {
        if (dock->objectName().startsWith(QStringLiteral("serial.session."))) {
            sessionDocks.append(dock);
        }
    }
    QVERIFY(!sessionDocks.isEmpty());
    QVERIFY(window.tabifiedDockWidgets(sessionDocks.first()).isEmpty());
    auto *plotDock = window.findChild<QDockWidget *>(QStringLiteral("plot.main"));
    QVERIFY(plotDock != nullptr);
    QVERIFY(!window.tabifiedDockWidgets(plotDock).isEmpty());
    for (int index = 0; index < tools.size(); ++index) {
        window.showTool(index);
        QCoreApplication::processEvents();
    }
    window.shutdown();
    QVERIFY(true);
}

QTEST_MAIN(TestApp)
#include "tst_app.moc"
