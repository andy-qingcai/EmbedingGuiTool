#include "shell/MainWindow.h"

#include "core/LogBus.h"
#include "tools/heatmap/HeatmapPane.h"
#include "tools/plot/PlotPane.h"
#include "tools/serial/SerialPane.h"

#include <QAction>
#include <QDateTime>
#include <QFontDatabase>
#include <QLabel>
#include <QPlainTextEdit>
#include <QSplitter>
#include <QStatusBar>
#include <QTabWidget>
#include <QToolBar>
#include <QVBoxLayout>

MainWindow::MainWindow(const QString &workspace, QWidget *parent)
    : QMainWindow(parent), m_workspace(workspace)
{
    setWindowTitle(QStringLiteral("EGT-CPP · 嵌入式工具箱（C++/Qt6）"));
    resize(1400, 900);

    m_tabs = new QTabWidget(this);
    m_tabs->setDocumentMode(true);
    m_tabs->addTab(new SerialPane(workspace, this), QStringLiteral("串口调试"));
    m_tabs->addTab(new PlotPane(this), QStringLiteral("绘图（性能）"));
    m_tabs->addTab(new HeatmapPane(this), QStringLiteral("热图（性能）"));

    m_log = new QPlainTextEdit(this);
    m_log->setReadOnly(true);
    m_log->setMaximumBlockCount(5000);
    m_log->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_log->setPlaceholderText(QStringLiteral("日志 / 状态"));

    auto *split = new QSplitter(Qt::Vertical, this);
    split->addWidget(m_tabs);
    split->addWidget(m_log);
    split->setStretchFactor(0, 1);
    split->setStretchFactor(1, 0);
    setCentralWidget(split);

    m_activity = new QToolBar(QStringLiteral("工具"), this);
    m_activity->setOrientation(Qt::Vertical);
    m_activity->setMovable(false);
    addToolBar(Qt::LeftToolBarArea, m_activity);
    for (int index = 0; index < m_tabs->count(); ++index) {
        QAction *action = m_activity->addAction(m_tabs->tabText(index));
        action->setCheckable(true);
        connect(action, &QAction::triggered, this, [this, index, action]() {
            m_tabs->setCurrentIndex(index);
            for (QAction *other : m_activity->actions()) {
                other->setChecked(other == action);
            }
        });
        if (index == 0) {
            action->setChecked(true);
        }
    }

    m_status = new QLabel(QStringLiteral("工作区：%1").arg(workspace), this);
    statusBar()->addWidget(m_status, 1);
    connect(LogBus::instance(), &LogBus::message, this, &MainWindow::showLogMessage);
    logMessage(QtInfoMsg, QStringLiteral("EGT-CPP 启动（Qt %1）").arg(qVersion()));
}

void MainWindow::startDemo()
{
    auto *serial = qobject_cast<SerialPane *>(m_tabs->widget(0));
    auto *plot = qobject_cast<PlotPane *>(m_tabs->widget(1));
    auto *heatmap = qobject_cast<HeatmapPane *>(m_tabs->widget(2));
    if (serial != nullptr) {
        serial->startDemo();
    }
    if (plot != nullptr) {
        plot->startDemo();
    }
    if (heatmap != nullptr) {
        heatmap->startDemo();
    }
}

void MainWindow::showTool(int index)
{
    if (index >= 0 && index < m_tabs->count()) {
        m_tabs->setCurrentIndex(index);
        if (index < m_activity->actions().size()) {
            m_activity->actions().at(index)->setChecked(true);
        }
    }
}

void MainWindow::showLogMessage(const QString &line)
{
    m_log->appendPlainText(line);
}
