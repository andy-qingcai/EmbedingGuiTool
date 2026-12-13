#include "shell/MainWindow.h"

#include "core/LogBus.h"
#include "core/Settings.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QDateTime>
#include <QDockWidget>
#include <QFontDatabase>
#include <QLabel>
#include <QMenu>
#include <QKeySequence>
#include <QMenu>
#include <QMenuBar>
#include <QPlainTextEdit>
#include <QStatusBar>
#include <QTabWidget>
#include <QStyleFactory>
#include <QTimer>
#include <QToolBar>

MainWindow::MainWindow(const QString &workspace, egt::ToolRegistry &tools, QWidget *parent)
    : QMainWindow(parent), m_workspace(workspace), m_tools(tools)
{
    setWindowTitle(QStringLiteral("EGT-CPP · 嵌入式工具箱（C++/Qt6）"));
    resize(1400, 900);
    m_systemPalette = QApplication::palette();
    m_settings = openSettings(workspace);
    m_services.add<Settings>(m_settings);

    m_log = new QPlainTextEdit(this);
    m_log->setReadOnly(true);
    m_log->setMaximumBlockCount(5000);
    m_log->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_log->setPlaceholderText(QStringLiteral("日志 / 状态"));
    m_logDock = new QDockWidget(QStringLiteral("日志"), this);
    m_logDock->setObjectName(QStringLiteral("logDock"));
    m_logDock->setWidget(m_log);
    m_logDock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable
                           | QDockWidget::DockWidgetClosable);
    m_logDock->setMinimumHeight(120);
    addDockWidget(Qt::BottomDockWidgetArea, m_logDock);
    setTabPosition(Qt::TopDockWidgetArea, QTabWidget::North);
    setTabPosition(Qt::BottomDockWidgetArea, QTabWidget::South);

    // A zero-size central widget gives QMainWindow a well-defined center;
    // the dock areas then tile around it instead of overlapping.
    auto *center = new QWidget(this);
    center->setMaximumSize(0, 0);
    setCentralWidget(center);
    setDockNestingEnabled(true);
    setDockOptions(QMainWindow::AllowNestedDocks | QMainWindow::AllowTabbedDocks
                   | QMainWindow::AnimatedDocks);

    m_activity = new QToolBar(QStringLiteral("工具"), this);
    m_activity->setObjectName(QStringLiteral("activityToolbar"));
    m_activity->setOrientation(Qt::Vertical);
    m_activity->setMovable(false);
    addToolBar(Qt::LeftToolBarArea, m_activity);

    m_status = new QLabel(QStringLiteral("工作区：%1").arg(workspace), this);
    statusBar()->addWidget(m_status, 1);
    buildMenus();
    const QByteArray geometry = m_settings->bytesValue(QStringLiteral("ui/geometry"));
    if (!geometry.isEmpty()) {
        restoreGeometry(geometry);
    }
    const QByteArray state = m_settings->bytesValue(QStringLiteral("ui/windowState"));
    if (!state.isEmpty()) {
        restoreState(state);
    }
    connect(LogBus::instance(), &LogBus::message, this, &MainWindow::showLogMessage);

    const QHash<QString, QString> shortcuts = {
        {QStringLiteral("autotest"), QStringLiteral("Ctrl+0")},
        {QStringLiteral("serial"), QStringLiteral("Ctrl+1")},
        {QStringLiteral("ppk2"), QStringLiteral("Ctrl+2")},
        {QStringLiteral("plot"), QStringLiteral("Ctrl+3")},
        {QStringLiteral("heatmap"), QStringLiteral("Ctrl+4")},
        {QStringLiteral("crc"), QStringLiteral("Ctrl+5")},
        {QStringLiteral("socket"), QStringLiteral("Ctrl+6")},
        {QStringLiteral("firmware"), QStringLiteral("Ctrl+7")},
        {QStringLiteral("rtt"), QStringLiteral("Ctrl+8")},
        {QStringLiteral("hci"), QStringLiteral("Ctrl+9")},
    };
    for (int index = 0; index < m_tools.size(); ++index) {
        egt::IToolModule *module = m_tools.at(index);
        const QString label = module->glyph().isEmpty() ? module->title() : module->glyph();
        QAction *action = m_activity->addAction(label);
        action->setToolTip(module->title());
        action->setCheckable(true);
        if (shortcuts.contains(module->id())) {
            action->setShortcut(QKeySequence(shortcuts.value(module->id())));
            action->setShortcutContext(Qt::WindowShortcut);
        }
        m_activityByModule.insert(module->id(), action);
        connect(action, &QAction::triggered, this, [this, module, action]() {
            activateModule(module);
            const QString first = m_moduleFirstPane.value(module->id());
            if (!first.isEmpty()) {
                focusPane(first);
            }
            for (QAction *other : m_activity->actions()) {
                other->setChecked(other == action);
            }
        });
    }

    // Activate every built-in module now. Activation only builds widgets and
    // starts idle services; no tool may open a hardware port here.
    for (int index = 0; index < m_tools.size(); ++index) {
        activateModule(m_tools.at(index));
    }
    if (!m_tools.isEmpty() && m_tools.at(0) != nullptr) {
        checkActivity(m_tools.at(0));
        focusPane(m_moduleFirstPane.value(m_tools.at(0)->id()));
    }

    applyTheme(m_settings->stringValue(QStringLiteral("ui/theme"), QStringLiteral("system")));
    QTimer::singleShot(0, this, [this]() {
        resizeDocks({m_logDock}, {180}, Qt::Vertical);
    });
    logMessage(QtInfoMsg, QStringLiteral("面板可拖动页签：拆分/浮动后可同时查看多个工具；视图菜单可重置布局"));
    logMessage(QtInfoMsg, QStringLiteral("EGT-CPP 启动（Qt %1）").arg(qVersion()));
}

MainWindow::~MainWindow()
{
    shutdown();
}

namespace {
QPalette darkPalette()
{
    QPalette palette;
    palette.setColor(QPalette::Window, QColor(0x18, 0x18, 0x18));
    palette.setColor(QPalette::WindowText, QColor(0xE6, 0xE6, 0xE6));
    palette.setColor(QPalette::Base, QColor(0x0D, 0x11, 0x17));
    palette.setColor(QPalette::AlternateBase, QColor(0x21, 0x26, 0x2D));
    palette.setColor(QPalette::ToolTipBase, QColor(0x21, 0x26, 0x2D));
    palette.setColor(QPalette::ToolTipText, QColor(0xE6, 0xE6, 0xE6));
    palette.setColor(QPalette::Text, QColor(0xE6, 0xE6, 0xE6));
    palette.setColor(QPalette::Button, QColor(0x21, 0x26, 0x2D));
    palette.setColor(QPalette::ButtonText, QColor(0xE6, 0xE6, 0xE6));
    palette.setColor(QPalette::BrightText, Qt::red);
    palette.setColor(QPalette::Link, QColor(0x58, 0xA6, 0xFF));
    palette.setColor(QPalette::Highlight, QColor(0x2F, 0x81, 0xF7));
    palette.setColor(QPalette::HighlightedText, Qt::white);
    palette.setColor(QPalette::PlaceholderText, QColor(0x8B, 0x94, 0x9E));
    palette.setColor(QPalette::Disabled, QPalette::Text, QColor(0x6E, 0x76, 0x81));
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(0x6E, 0x76, 0x81));
    return palette;
}

QPalette lightPalette()
{
    QPalette palette;
    palette.setColor(QPalette::Window, QColor(0xF6, 0xF8, 0xFA));
    palette.setColor(QPalette::WindowText, QColor(0x1F, 0x23, 0x28));
    palette.setColor(QPalette::Base, Qt::white);
    palette.setColor(QPalette::AlternateBase, QColor(0xF0, 0xF3, 0xF6));
    palette.setColor(QPalette::ToolTipBase, QColor(0xFF, 0xFF, 0xDC));
    palette.setColor(QPalette::ToolTipText, QColor(0x1F, 0x23, 0x28));
    palette.setColor(QPalette::Text, QColor(0x1F, 0x23, 0x28));
    palette.setColor(QPalette::Button, QColor(0xF6, 0xF8, 0xFA));
    palette.setColor(QPalette::ButtonText, QColor(0x1F, 0x23, 0x28));
    palette.setColor(QPalette::BrightText, Qt::red);
    palette.setColor(QPalette::Link, QColor(0x09, 0x69, 0xDA));
    palette.setColor(QPalette::Highlight, QColor(0x09, 0x69, 0xDA));
    palette.setColor(QPalette::HighlightedText, Qt::white);
    palette.setColor(QPalette::PlaceholderText, QColor(0x6E, 0x76, 0x81));
    return palette;
}
} // namespace

void MainWindow::buildMenus()
{
    // The activity bar is deliberately compact; with many plugins its tail can
    // fall into the toolbar overflow. A text menu makes every registered tool
    // reachable regardless of the bar's width/height.
    QMenu *toolsMenu = menuBar()->addMenu(QStringLiteral("工具"));
    for (int index = 0; index < m_tools.size(); ++index) {
        egt::IToolModule *module = m_tools.at(index);
        if (module == nullptr) {
            continue;
        }
        QAction *action = toolsMenu->addAction(module->title());
        connect(action, &QAction::triggered, this, [this, module]() {
            activateModule(module);
            const QString first = m_moduleFirstPane.value(module->id());
            if (!first.isEmpty()) {
                focusPane(first);
            }
            checkActivity(module);
        });
    }

    m_viewMenu = menuBar()->addMenu(QStringLiteral("视图"));
    auto *themeMenu = m_viewMenu->addMenu(QStringLiteral("主题"));
    auto *group = new QActionGroup(this);
    group->setExclusive(true);
    const QList<QPair<QString, QString>> themes = {
        {QStringLiteral("system"), QStringLiteral("跟随系统")},
        {QStringLiteral("light"), QStringLiteral("浅色")},
        {QStringLiteral("dark"), QStringLiteral("深色")},
    };
    for (const auto &[id, label] : themes) {
        QAction *action = themeMenu->addAction(label);
        action->setCheckable(true);
        action->setData(id);
        action->setChecked(m_settings->stringValue(QStringLiteral("ui/theme"),
                                                  QStringLiteral("system")) == id);
        group->addAction(action);
        connect(action, &QAction::triggered, this, [this, id]() { applyTheme(id); });
    }
    m_viewMenu->addSeparator();
    m_panesMenu = m_viewMenu->addMenu(QStringLiteral("工具面板"));
    QAction *logAction = m_viewMenu->addAction(QStringLiteral("显示日志面板"));
    logAction->setCheckable(true);
    logAction->setChecked(true);
    connect(logAction, &QAction::toggled, this, [this](bool visible) {
        m_logDock->setVisible(visible);
    });
    connect(m_logDock, &QDockWidget::visibilityChanged, logAction, [logAction](bool visible) {
        logAction->setChecked(visible);
    });
    m_viewMenu->addSeparator();
    auto *embedMenu = m_viewMenu->addMenu(QStringLiteral("嵌入当前工具"));
    const QList<QPair<QString, Qt::DockWidgetArea>> embedAreas = {
        {QStringLiteral("上方"), Qt::TopDockWidgetArea},
        {QStringLiteral("下方"), Qt::BottomDockWidgetArea},
        {QStringLiteral("左侧"), Qt::LeftDockWidgetArea},
        {QStringLiteral("右侧"), Qt::RightDockWidgetArea},
    };
    for (const auto &[label, area] : embedAreas) {
        QAction *action = embedMenu->addAction(label);
        connect(action, &QAction::triggered, this, [this, area]() { embedCurrentPane(area); });
    }
    QAction *maximizeAction = m_viewMenu->addAction(QStringLiteral("最大化/还原当前工具"));
    maximizeAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+M")));
    connect(maximizeAction, &QAction::triggered, this, &MainWindow::toggleMaximizeCurrentPane);
    QAction *floatAction = m_viewMenu->addAction(QStringLiteral("浮动当前工具"));
    connect(floatAction, &QAction::triggered, this, [this]() {
        if (QDockWidget *dock = m_panes.value(m_currentPane, nullptr)) {
            dock->setFloating(true);
            dock->resize(900, 600);
            dock->show();
            dock->raise();
        }
    });
    QAction *dockAction = m_viewMenu->addAction(QStringLiteral("停靠当前工具"));
    connect(dockAction, &QAction::triggered, this, [this]() {
        if (QDockWidget *dock = m_panes.value(m_currentPane, nullptr)) {
            dock->setFloating(false);
            addDockWidget(Qt::TopDockWidgetArea, dock);
            dock->show();
            dock->raise();
        }
    });
    m_viewMenu->addSeparator();
    QAction *resetAction = m_viewMenu->addAction(QStringLiteral("重置工具布局"));
    connect(resetAction, &QAction::triggered, this, &MainWindow::resetLayout);
}

void MainWindow::applyTheme(const QString &theme)
{
    m_theme = theme;
    m_settings->setValue(QStringLiteral("ui/theme"), theme);
    QApplication::setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    if (theme == QStringLiteral("dark")) {
        QApplication::setPalette(darkPalette());
    } else if (theme == QStringLiteral("light")) {
        QApplication::setPalette(lightPalette());
    } else {
        QApplication::setPalette(m_systemPalette);
    }
}

void MainWindow::embedCurrentPane(Qt::DockWidgetArea area)
{
    QDockWidget *dock = m_panes.value(m_currentPane, nullptr);
    if (dock == nullptr) {
        return;
    }
    if (m_maximizedDock == dock) {
        toggleMaximizeCurrentPane();
    }
    dock->setFloating(false);
    addDockWidget(area, dock);
    dock->show();
    dock->raise();
}

void MainWindow::toggleMaximizeCurrentPane()
{
    if (m_maximizedDock != nullptr) {
        if (m_maximizedFloating) {
            m_maximizedDock->showNormal();
            m_maximizedDock->setFloating(false);
            addDockWidget(Qt::TopDockWidgetArea, m_maximizedDock);
        }
        for (auto it = m_maximizedVisibility.cbegin(); it != m_maximizedVisibility.cend(); ++it) {
            if (QDockWidget *dock = m_panes.value(it.key(), nullptr)) {
                dock->setVisible(it.value());
            }
        }
        m_maximizedVisibility.clear();
        m_maximizedDock = nullptr;
        m_maximizedFloating = false;
        return;
    }
    QDockWidget *dock = m_panes.value(m_currentPane, nullptr);
    if (dock == nullptr) {
        return;
    }
    m_maximizedDock = dock;
    m_maximizedFloating = dock->isFloating();
    if (m_maximizedFloating) {
        dock->showMaximized();
        return;
    }
    for (auto it = m_panes.cbegin(); it != m_panes.cend(); ++it) {
        if (!it.value()->isVisible()) {
            continue;
        }
        m_maximizedVisibility.insert(it.key(), true);
        if (it.value() != dock) {
            it.value()->hide();
        }
    }
    dock->show();
    dock->raise();
}

void MainWindow::resetLayout()
{
    if (m_maximizedDock != nullptr) {
        toggleMaximizeCurrentPane();
    }
    if (m_primaryPane.isEmpty()) {
        return;
    }
    QDockWidget *primary = m_panes.value(m_primaryPane, nullptr);
    if (primary == nullptr) {
        return;
    }
    for (auto it = m_panes.cbegin(); it != m_panes.cend(); ++it) {
        if (it.key().startsWith(QStringLiteral("serial.session."))) {
            continue;
        }
        it.value()->setFloating(false);
        addDockWidget(Qt::TopDockWidgetArea, it.value());
        it.value()->show();
    }
    for (auto it = m_panes.cbegin(); it != m_panes.cend(); ++it) {
        if (it.key() == m_primaryPane || it.key().startsWith(QStringLiteral("serial.session."))) {
            continue;
        }
        tabifyDockWidget(primary, it.value());
    }
    primary->raise();
    m_logDock->show();
    resizeDocks({m_logDock}, {180}, Qt::Vertical);
}

void MainWindow::setTheme(const QString &theme)
{
    applyTheme(theme);
}

void MainWindow::saveWindowState()
{
    if (m_settings == nullptr) {
        return;
    }
    m_settings->setValue(QStringLiteral("ui/geometry"), saveGeometry());
    m_settings->setValue(QStringLiteral("ui/windowState"), saveState());
    m_settings->sync();
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    saveWindowState();
    QMainWindow::closeEvent(event);
}

void MainWindow::activateModule(egt::IToolModule *module)
{
    if (module == nullptr || m_activated.contains(module)) {
        return;
    }
    m_activated.append(module);
    module->activate(*this);
}

void MainWindow::addPane(const egt::PaneSpec &pane)
{
    if (pane.id.isEmpty() || pane.create == nullptr || m_panes.contains(pane.id)) {
        return;
    }
    QWidget *content = pane.create(this);
    if (content == nullptr) {
        reportError(QStringLiteral("工具页 %1 创建失败").arg(pane.id));
        return;
    }
    auto *dock = new QDockWidget(pane.title, this);
    dock->setObjectName(pane.id);
    dock->setWidget(content);
    dock->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable
                      | QDockWidget::DockWidgetClosable);
    m_panes.insert(pane.id, dock);

    if (m_primaryPane.isEmpty()) {
        addDockWidget(Qt::TopDockWidgetArea, dock);
        m_primaryPane = pane.id;
    } else if (pane.placement == egt::PaneSpec::Placement::Split) {
        // A separate dock area is the reliable way to get real side-by-side
        // columns; splitting a tab group can put the new dock back into a tab.
        if (m_splitAnchor == nullptr) {
            addDockWidget(Qt::RightDockWidgetArea, dock);
            m_splitAnchor = dock;
        } else if (m_splitAnchor != dock) {
            splitDockWidget(m_splitAnchor, dock, Qt::Horizontal);
        }
    } else {
        tabifyDockWidget(m_panes.value(m_primaryPane), dock);
    }
    dock->show();
    dock->raise();
    m_currentPane = pane.id;

    if (m_panesMenu != nullptr) {
        // QDockWidget's own toggle action tracks tabified/closed state
        // correctly; a hand-rolled visibilityChanged connection would treat
        // inactive tabs as "hidden" and remove them from the tab bar.
        QAction *showAction = dock->toggleViewAction();
        showAction->setText(pane.title);
        m_panesMenu->addAction(showAction);
    }

    const QString moduleId = pane.id.section(QLatin1Char('.'), 0, 0);
    if (!m_moduleFirstPane.contains(moduleId)) {
        m_moduleFirstPane.insert(moduleId, pane.id);
    }
}

void MainWindow::removePane(const QString &id)
{
    QDockWidget *dock = m_panes.take(id);
    if (dock == nullptr) {
        return;
    }
    if (m_splitAnchor == dock) {
        m_splitAnchor = nullptr;
    }
    removeDockWidget(dock);
    dock->deleteLater();
    if (m_primaryPane == id) {
        m_primaryPane = m_panes.isEmpty() ? QString() : m_panes.constBegin().key();
    }
}

void MainWindow::setPaneTitle(const QString &id, const QString &title)
{
    if (QDockWidget *dock = m_panes.value(id, nullptr)) {
        dock->setWindowTitle(title);
    }
}

void MainWindow::focusPane(const QString &paneId)
{
    QDockWidget *dock = m_panes.value(paneId, nullptr);
    if (dock == nullptr) {
        return;
    }
    dock->show();
    dock->raise();
    m_currentPane = paneId;
    const QString moduleId = paneId.section(QLatin1Char('.'), 0, 0);
    if (QAction *action = m_activityByModule.value(moduleId, nullptr)) {
        for (QAction *other : m_activity->actions()) {
            other->setChecked(other == action);
        }
    }
}

void MainWindow::checkActivity(egt::IToolModule *module)
{
    if (module == nullptr) {
        return;
    }
    if (QAction *action = m_activityByModule.value(module->id(), nullptr)) {
        for (QAction *other : m_activity->actions()) {
            other->setChecked(other == action);
        }
    }
}

void MainWindow::startDemo()
{
    for (egt::IToolModule *module : m_activated) {
        module->startDemo();
    }
}

void MainWindow::showTool(int index)
{
    egt::IToolModule *module = m_tools.at(index);
    if (module == nullptr) {
        return;
    }
    activateModule(module);
    focusPane(m_moduleFirstPane.value(module->id()));
    checkActivity(module);
}

void MainWindow::shutdown()
{
    if (m_shutdownDone) {
        return;
    }
    m_shutdownDone = true;
    for (int i = m_activated.size() - 1; i >= 0; --i) {
        m_activated.at(i)->deactivate();
    }
    m_services.clear();
    saveWindowState();
}

void MainWindow::reportError(const QString &message)
{
    logMessage(QtCriticalMsg, message);
    m_status->setText(message);
}

void MainWindow::log(const QString &message)
{
    logMessage(QtInfoMsg, message);
}

QString MainWindow::workspace() const
{
    return m_workspace;
}

egt::ServiceRegistry &MainWindow::services()
{
    return m_services;
}

void MainWindow::showLogMessage(const QString &line)
{
    m_log->appendPlainText(line);
}
