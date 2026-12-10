#include "tools/serial/SerialPane.h"

#include "core/LogBus.h"
#include "tools/serial/SerialSession.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QSerialPortInfo>
#include <QTextCursor>
#include <QTimer>
#include <QVBoxLayout>

namespace {
constexpr qsizetype kDisplayBytes = 64 * 1024;
constexpr int kTextLineChars = 120;
}

SerialPane::SerialPane(const QString &workspace, QWidget *parent)
    : QWidget(parent), m_workspace(workspace)
{
    m_session = new SerialSession(this);

    m_portCombo = new QComboBox(this);
    m_portCombo->setMinimumWidth(260);
    auto *refresh = new QPushButton(QStringLiteral("刷新"), this);
    m_baudCombo = new QComboBox(this);
    for (int baud : {9600, 115200, 460800, 921600, 2000000, 4000000}) {
        m_baudCombo->addItem(QString::number(baud), baud);
    }
    m_baudCombo->setCurrentText(QStringLiteral("115200"));
    m_captureCheck = new QCheckBox(QStringLiteral("落盘"), this);
    m_captureCheck->setChecked(true);
    m_openButton = new QPushButton(QStringLiteral("打开"), this);
    m_closeButton = new QPushButton(QStringLiteral("关闭"), this);
    m_closeButton->setEnabled(false);
    auto *clear = new QPushButton(QStringLiteral("清屏"), this);

    auto *top = new QHBoxLayout();
    top->addWidget(new QLabel(QStringLiteral("端口"), this));
    top->addWidget(m_portCombo, 1);
    top->addWidget(refresh);
    top->addWidget(new QLabel(QStringLiteral("波特率"), this));
    top->addWidget(m_baudCombo);
    top->addWidget(m_captureCheck);
    top->addWidget(m_openButton);
    top->addWidget(m_closeButton);

    m_modeCombo = new QComboBox(this);
    m_modeCombo->addItem(QStringLiteral("文本"), 0);
    m_modeCombo->addItem(QStringLiteral("HEX"), 1);
    m_sendEdit = new QLineEdit(this);
    m_sendEdit->setPlaceholderText(QStringLiteral("发送文本（回车发送）"));
    m_sendButton = new QPushButton(QStringLiteral("发送"), this);

    auto *sendRow = new QHBoxLayout();
    sendRow->addWidget(new QLabel(QStringLiteral("显示"), this));
    sendRow->addWidget(m_modeCombo);
    sendRow->addWidget(clear);
    sendRow->addStretch(1);
    sendRow->addWidget(m_sendEdit, 2);
    sendRow->addWidget(m_sendButton);

    m_view = new QPlainTextEdit(this);
    m_view->setReadOnly(true);
    m_view->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_view->setMaximumBlockCount(5000);
    m_view->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));

    m_status = new QLabel(QStringLiteral("未打开"), this);
    m_rate = new QLabel(QStringLiteral("RX 0 B/s · TX 0 B"), this);
    auto *bottom = new QHBoxLayout();
    bottom->addWidget(m_status, 1);
    bottom->addWidget(m_rate);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(top);
    layout->addLayout(sendRow);
    layout->addWidget(m_view, 1);
    layout->addLayout(bottom);

    connect(refresh, &QPushButton::clicked, this, &SerialPane::refreshPorts);
    connect(m_openButton, &QPushButton::clicked, this, &SerialPane::openPort);
    connect(m_closeButton, &QPushButton::clicked, this, &SerialPane::closePort);
    connect(m_sendButton, &QPushButton::clicked, this, &SerialPane::sendLine);
    connect(m_sendEdit, &QLineEdit::returnPressed, this, &SerialPane::sendLine);
    connect(m_view, &QPlainTextEdit::textChanged, this, [this]() {
        if (m_view->document()->blockCount() > 15000) {
            // Qt trims at maximumBlockCount; nothing else to do.
        }
    });
    connect(clear, &QPushButton::clicked, m_view, &QPlainTextEdit::clear);
    connect(m_session, &SerialSession::opened, this, &SerialPane::onOpened);
    connect(m_session, &SerialSession::closed, this, [this]() {
        m_status->setText(QStringLiteral("已关闭"));
        m_openButton->setEnabled(true);
        m_closeButton->setEnabled(false);
    });
    connect(m_session, &SerialSession::failure, this, [this](const QString &message) {
        m_status->setText(message);
        logMessage(QtWarningMsg, message);
    });
    connect(m_session, &SerialSession::stats, this, &SerialPane::onStats);

    m_drainTimer = new QTimer(this);
    m_drainTimer->setInterval(16);
    connect(m_drainTimer, &QTimer::timeout, this, &SerialPane::drain);
    m_drainTimer->start();

    refreshPorts();
}

void SerialPane::startDemo()
{
    const int index = m_portCombo->findData(QStringLiteral("sim://perf"));
    if (index >= 0) {
        m_portCombo->setCurrentIndex(index);
        m_captureCheck->setChecked(false);
        openPort();
    }
}

SerialPane::~SerialPane()
{
    if (m_session != nullptr) {
        m_session->close();
    }
}

void SerialPane::refreshPorts()
{
    const QString current = m_portCombo->currentData().toString();
    m_portCombo->clear();
    const auto ports = QSerialPortInfo::availablePorts();
    for (const QSerialPortInfo &port : ports) {
        m_portCombo->addItem(QStringLiteral("%1 - %2").arg(port.portName(), port.description()),
                             port.portName());
    }
    m_portCombo->addItem(QStringLiteral("sim://perf（性能演示，约 6.5 MB/s）"),
                         QStringLiteral("sim://perf"));
    const int index = m_portCombo->findData(current);
    if (index >= 0) {
        m_portCombo->setCurrentIndex(index);
    }
    if (ports.isEmpty()) {
        m_status->setText(QStringLiteral("没有发现串口，可用 sim://perf 演示"));
    }
}

void SerialPane::openPort()
{
    const QString port = m_portCombo->currentData().toString();
    if (port.isEmpty()) {
        return;
    }
    m_session->open(port, m_baudCombo->currentData().toInt(), m_captureCheck->isChecked(),
                    m_workspace);
    m_openButton->setEnabled(false);
    m_status->setText(QStringLiteral("正在打开 %1…").arg(port));
}

void SerialPane::closePort()
{
    m_session->close();
}

void SerialPane::sendLine()
{
    const QString text = m_sendEdit->text();
    if (!text.isEmpty() && m_session->isOpen()) {
        m_session->write(text.toUtf8() + "\r\n");
        m_sendEdit->clear();
    }
}

void SerialPane::onOpened(bool ok, const QString &message)
{
    m_status->setText(message);
    m_openButton->setEnabled(!ok);
    m_closeButton->setEnabled(ok);
    if (ok) {
        logMessage(QtInfoMsg, message);
    } else {
        logMessage(QtWarningMsg, message);
    }
}

void SerialPane::onStats(quint64 rx, quint64 tx, quint64 dropped, int rate)
{
    QString text = QStringLiteral("RX %1 B/s · %2 B · TX %3 B · 缓冲 %4 B")
                       .arg(rate)
                       .arg(rx)
                       .arg(tx)
                       .arg(m_session->buffered());
    if (dropped != m_lastDropped) {
        text += QStringLiteral(" · 丢弃 %1 B").arg(dropped);
        m_lastDropped = dropped;
    }
    m_rate->setText(text);
}

void SerialPane::drain()
{
    const QByteArray data = m_session->read(kDisplayBytes);
    if (data.isEmpty()) {
        return;
    }
    appendText(data.left(kDisplayBytes));
    ++m_frames;
}

void SerialPane::appendText(const QByteArray &data)
{
    QString text;
    if (m_modeCombo->currentData().toInt() == 1) {
        // 32 bytes per line keeps the block count (and memory) bounded at MB/s.
        for (qsizetype offset = 0; offset < data.size(); offset += 32) {
            text += QString::fromLatin1(data.mid(offset, 32).toHex(' ').toUpper());
            text += QLatin1Char('\n');
        }
    } else {
        text = QString::fromUtf8(data);
        int column = 0;
        for (int i = 0; i < text.size(); ++i) {
            if (text.at(i) == QLatin1Char('\n')) {
                column = 0;
            } else if (++column >= kTextLineChars) {
                text.insert(i + 1, QLatin1Char('\n'));
                ++i;
                column = 0;
            }
        }
        if (!text.isEmpty() && !text.endsWith(QLatin1Char('\n'))) {
            text.append(QLatin1Char('\n'));
        }
    }
    QTextCursor cursor = m_view->textCursor();
    cursor.movePosition(QTextCursor::End);
    cursor.insertText(text);
    m_view->setTextCursor(cursor);
    m_view->verticalScrollBar()->setValue(m_view->verticalScrollBar()->maximum());
}
