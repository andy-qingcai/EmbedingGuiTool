#include "app/BuiltinTools.h"
#include "shell/MainWindow.h"

#include <QTabWidget>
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
    QVERIFY(tools.size() >= 6);
    MainWindow window(dir.path(), tools);
    window.show();
    QVERIFY(!window.findChildren<QTabWidget *>().isEmpty());
    for (int index = 0; index < tools.size(); ++index) {
        window.showTool(index);
        QCoreApplication::processEvents();
    }
    window.shutdown();
    QVERIFY(true);
}

QTEST_MAIN(TestApp)
#include "tst_app.moc"
