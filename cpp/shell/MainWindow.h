#pragma once

#include <QMainWindow>

class QLabel;
class QPlainTextEdit;
class QTabWidget;
class QToolBar;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(const QString &workspace, QWidget *parent = nullptr);
    void startDemo();
    void showTool(int index);

private slots:
    void showLogMessage(const QString &line);

private:
    QString m_workspace;
    QTabWidget *m_tabs = nullptr;
    QPlainTextEdit *m_log = nullptr;
    QToolBar *m_activity = nullptr;
    QLabel *m_status = nullptr;
};
