#pragma once

#include "platform/ServiceRegistry.h"
#include "platform/ToolModule.h"
#include "platform/ToolRegistry.h"

#include <memory>

#include <QHash>
#include <QMainWindow>
#include <Qt>
#include <QPalette>

class QAction;
class QLabel;
class QMenu;
class QPlainTextEdit;
class QDockWidget;
class QToolBar;
class QCloseEvent;
class Settings;

/// The workbench shell. Tools see it only through IToolHost: they add panes,
/// report errors and read the injected ServiceRegistry. MainWindow never
/// includes a tool implementation.
class MainWindow : public QMainWindow, public egt::IToolHost {
    Q_OBJECT
public:
    MainWindow(const QString &workspace, egt::ToolRegistry &tools, QWidget *parent = nullptr);
    ~MainWindow() override;

    void startDemo();
    void showTool(int index);
    void shutdown();
    void setTheme(const QString &theme);
    void resetLayout();
    void embedCurrentPane(Qt::DockWidgetArea area);
    void toggleMaximizeCurrentPane();

    // IToolHost
    void addPane(const egt::PaneSpec &pane) override;
    void removePane(const QString &id) override;
    void setPaneTitle(const QString &id, const QString &title) override;
    void reportError(const QString &message) override;
    void log(const QString &message) override;
    QString workspace() const override;
    egt::ServiceRegistry &services() override;

protected:
    void closeEvent(QCloseEvent *event) override;

private slots:
    void showLogMessage(const QString &line);

private:
    void activateModule(egt::IToolModule *module);
    void buildMenus();
    void applyTheme(const QString &theme);
    void saveWindowState();
    void focusPane(const QString &paneId);
    void checkActivity(egt::IToolModule *module);

    QString m_workspace;
    std::shared_ptr<Settings> m_settings;
    QPalette m_systemPalette;
    QString m_theme;
    QMenu *m_viewMenu = nullptr;
    egt::ToolRegistry &m_tools;
    egt::ServiceRegistry m_services;
    QPlainTextEdit *m_log = nullptr;
    QDockWidget *m_logDock = nullptr;
    QHash<QString, QDockWidget *> m_panes;
    QString m_primaryPane;
    QString m_currentPane;
    QDockWidget *m_splitAnchor = nullptr;
    QDockWidget *m_maximizedDock = nullptr;
    QHash<QString, bool> m_maximizedVisibility;
    bool m_maximizedFloating = false;
    QMenu *m_panesMenu = nullptr;
    QToolBar *m_activity = nullptr;
    QLabel *m_status = nullptr;
    QHash<QString, QString> m_moduleFirstPane;
    QHash<QString, QAction *> m_activityByModule;
    QList<egt::IToolModule *> m_activated;
    bool m_shutdownDone = false;
};
