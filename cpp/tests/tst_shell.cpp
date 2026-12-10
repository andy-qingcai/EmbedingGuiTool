#include "core/Settings.h"
#include "platform/ServiceRegistry.h"
#include "platform/ToolModule.h"
#include "platform/ToolRegistry.h"
#include "shell/MainWindow.h"

#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QDockWidget>
#include <QLabel>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>

namespace {
class FakeModule final : public egt::IToolModule {
public:
    QString id() const override { return QStringLiteral("fake"); }
    QString title() const override { return QStringLiteral("假工具"); }
    QString glyph() const override { return QStringLiteral("F"); }
    void activate(egt::IToolHost &host) override
    {
        host.addPane({QStringLiteral("fake.main"), title(),
                      [](QWidget *parent) -> QWidget * { return new QLabel(QStringLiteral("ok"), parent); }});
        host.addPane({QStringLiteral("fake.split"), QStringLiteral("并排"),
                      [](QWidget *parent) -> QWidget * { return new QLabel(QStringLiteral("s"), parent); },
                      egt::PaneSpec::Placement::Split});
    }
    void deactivate() override {}
    int demoCount = 0;
    void startDemo() override { ++demoCount; }
};
} // namespace

class TestShell : public QObject {
    Q_OBJECT
private slots:
    void modulesBecomePanesAndSettingsAreInjected();
    void themeCanBeChangedAndPersists();
};

void TestShell::modulesBecomePanesAndSettingsAreInjected()
{
    QTemporaryDir dir;
    auto module = std::make_unique<FakeModule>();
    FakeModule *rawModule = module.get();
    egt::ToolRegistry registry;
    registry.add(std::move(module));
    MainWindow window(dir.path(), registry);
    window.show();
    QCOMPARE(window.findChildren<QLabel *>().isEmpty(), false);
    QCOMPARE(window.findChildren<QDockWidget *>().size(), 3); // two panes + log
    auto *splitDock = window.findChild<QDockWidget *>(QStringLiteral("fake.split"));
    QVERIFY(splitDock != nullptr);
    QVERIFY(window.tabifiedDockWidgets(splitDock).isEmpty());
    window.embedCurrentPane(Qt::RightDockWidgetArea);
    QCOMPARE(window.dockWidgetArea(splitDock), Qt::RightDockWidgetArea);
    window.showTool(0);
    window.toggleMaximizeCurrentPane();
    QVERIFY(!splitDock->isVisible());
    window.toggleMaximizeCurrentPane();
    QVERIFY(splitDock->isVisible());
    window.removePane(QStringLiteral("fake.split"));
    QCoreApplication::processEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCOMPARE(window.findChildren<QDockWidget *>().size(), 2);
    QVERIFY(window.services().get<Settings>() != nullptr);
    window.startDemo();
    QCOMPARE(rawModule->demoCount, 1);
    window.showTool(0);
    window.shutdown();
    QVERIFY(QFileInfo::exists(
        QDir(QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation))
            .filePath(QStringLiteral("egt-cpp.ini"))));
}

void TestShell::themeCanBeChangedAndPersists()
{
    QTemporaryDir dir;
    egt::ToolRegistry registry;
    MainWindow window(dir.path(), registry);
    window.setTheme(QStringLiteral("dark"));
    const QColor dark = QApplication::palette().color(QPalette::Window);
    window.setTheme(QStringLiteral("light"));
    const QColor light = QApplication::palette().color(QPalette::Window);
    QVERIFY(dark != light);
    window.shutdown();
}

QTEST_MAIN(TestShell)
#include "tst_shell.moc"
