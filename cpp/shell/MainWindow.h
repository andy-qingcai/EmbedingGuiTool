#pragma once

#include "platform/ServiceRegistry.h"
#include "platform/ToolModule.h"
#include "platform/ToolRegistry.h"

#include <QHash>
#include <QMainWindow>

class QAction;
class QLabel;
class QPlainTextEdit;
class QTabWidget;
class QToolBar;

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

    // IToolHost
    void addPane(const egt::PaneSpec &pane) override;
    void removePane(const QString &id) override;
    void setPaneTitle(const QString &id, const QString &title) override;
    void reportError(const QString &message) override;
    void log(const QString &message) override;
    QString workspace() const override;
    egt::ServiceRegistry &services() override;

private slots:
    void showLogMessage(const QString &line);

private:
    void activateModule(egt::IToolModule *module);
    void focusPane(const QString &paneId);
    void checkActivity(egt::IToolModule *module);

    QString m_workspace;
    egt::ToolRegistry &m_tools;
    egt::ServiceRegistry m_services;
    QTabWidget *m_tabs = nullptr;
    QPlainTextEdit *m_log = nullptr;
    QToolBar *m_activity = nullptr;
    QLabel *m_status = nullptr;
    QHash<QString, int> m_paneIndex;
    QHash<QString, QString> m_moduleFirstPane;
    QHash<QString, QAction *> m_activityByModule;
    QList<egt::IToolModule *> m_activated;
    bool m_shutdownDone = false;
};
