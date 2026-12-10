#include "app/BuiltinTools.h"
#include "core/LogBus.h"
#include "shell/MainWindow.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QStyleFactory>
#include <QTimer>

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("EGT-CPP"));
    app.setApplicationVersion(QStringLiteral("0.1.0"));
    app.setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    LogBus::install();

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("EGT 嵌入式工具箱（C++/Qt6 性能版）"));
    parser.addHelpOption();
    parser.addVersionOption();
    QCommandLineOption workspaceOption(
        QStringLiteral("workspace"), QStringLiteral("数据落盘目录"), QStringLiteral("dir"));
    parser.addOption(workspaceOption);
    QCommandLineOption demoOption(QStringLiteral("demo"),
                                  QStringLiteral("启动性能演示（串口模拟源 + 绘图 + 热图）"));
    parser.addOption(demoOption);
    QCommandLineOption screenshotOption(QStringLiteral("screenshot"),
                                        QStringLiteral("保存窗口截图后退出"),
                                        QStringLiteral("path"));
    parser.addOption(screenshotOption);
    QCommandLineOption exitOption(QStringLiteral("exit-after-ms"),
                                  QStringLiteral("运行 N 毫秒后退出"),
                                  QStringLiteral("ms"));
    parser.addOption(exitOption);
    QCommandLineOption themeOption(QStringLiteral("theme"),
                                   QStringLiteral("主题：system / light / dark"),
                                   QStringLiteral("name"));
    parser.addOption(themeOption);
    QCommandLineOption tabOption(QStringLiteral("tab"),
                                 QStringLiteral("启动时显示的工具页（0 串口 / 1 绘图 / 2 热图）"),
                                 QStringLiteral("index"));
    parser.addOption(tabOption);
    parser.process(app);

    QString workspace = parser.value(workspaceOption);
    if (workspace.isEmpty()) {
        workspace = qEnvironmentVariable("EGT_CPP_WORKSPACE");
    }
    if (workspace.isEmpty()) {
        workspace = QDir::currentPath();
    }
    QDir().mkpath(workspace);

    egt::ToolRegistry tools = egt::makeBuiltinTools();
    MainWindow window(workspace, tools);
    window.show();
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &window, &MainWindow::shutdown);
    if (parser.isSet(themeOption)) {
        window.setTheme(parser.value(themeOption));
    }
    if (parser.isSet(demoOption)) {
        window.startDemo();
    }
    if (parser.isSet(tabOption)) {
        window.showTool(parser.value(tabOption).toInt());
    }
    if (parser.isSet(screenshotOption)) {
        const QString path = parser.value(screenshotOption);
        QTimer::singleShot(1600, &window, [&window, &app, path]() {
            window.grab().save(path);
            app.quit();
        });
    } else if (parser.isSet(exitOption)) {
        bool ok = false;
        const int ms = parser.value(exitOption).toInt(&ok);
        if (ok) {
            QTimer::singleShot(ms, &app, &QCoreApplication::quit);
        }
    }
    return app.exec();
}
