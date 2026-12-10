#include "tools/serial/presentation/SerialSessionView.h"

#include "tools/serial/domain/SerialConfig.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QTextCursor>
#include <QVBoxLayout>

namespace egt::serial {

SerialSessionView::SerialSessionView(QString sessionId, SerialConfig config,
                                     FramingMode initialFraming,
                                     FramingCallback onFraming, SendCallback onSend,
                                     CloseCallback onClose, QWidget *parent)
    : QWidget(parent),
      m_sessionId(std::move(sessionId)),
      m_config(std::move(config)),
      m_onFraming(std::move(onFraming)),
      m_onSend(std::move(onSend)),
      m_onClose(std::move(onClose))
{
    m_header = new QLabel(this);
    m_header->setText(QStringLiteral("%1 · %2").arg(m_config.displayName(), m_config.describe()));
    m_closeButton = new QPushButton(QStringLiteral("关闭"), this);
    m_framingCombo = new QComboBox(this);
    m_framingCombo->addItem(QStringLiteral("按块"), static_cast<int>(FramingMode::Chunk));
    m_framingCombo->addItem(QStringLiteral("按行"), static_cast<int>(FramingMode::Line));
    m_framingCombo->setCurrentIndex(initialFraming == FramingMode::Line ? 1 : 0);
    m_modeCombo = new QComboBox(this);
    m_modeCombo->addItem(QStringLiteral("文本"), false);
    m_modeCombo->addItem(QStringLiteral("HEX"), true);

    auto *head = new QHBoxLayout();
    head->addWidget(m_header, 1);
    head->addWidget(new QLabel(QStringLiteral("分帧"), this));
    head->addWidget(m_framingCombo);
    head->addWidget(m_modeCombo);
    head->addWidget(m_closeButton);

    m_view = new QPlainTextEdit(this);
    m_view->setReadOnly(true);
    m_view->setMaximumBlockCount(5000);
    m_view->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_view->setPlaceholderText(QStringLiteral("等待数据…"));

    m_sendEdit = new QLineEdit(this);
    m_sendEdit->setPlaceholderText(QStringLiteral("输入要发送的文本或 HEX（如 01 03 00 00）"));
    m_enterCheck = new QCheckBox(QStringLiteral("回车发送"), this);
    m_enterCheck->setChecked(true);
    m_sendButton = new QPushButton(QStringLiteral("发送"), this);
    auto *sendRow = new QHBoxLayout();
    sendRow->addWidget(m_sendEdit, 1);
    sendRow->addWidget(m_enterCheck);
    sendRow->addWidget(m_sendButton);

    m_stats = new QLabel(QStringLiteral("RX 0 B · TX 0 B"), this);
    auto *layout = new QVBoxLayout(this);
    layout->addLayout(head);
    layout->addWidget(m_view, 1);
    layout->addLayout(sendRow);
    layout->addWidget(m_stats);

    connect(m_closeButton, &QPushButton::clicked, this, [this]() {
        if (m_onClose) {
            m_onClose();
        }
    });
    connect(m_modeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this]() {
        m_hex = m_modeCombo->currentData().toBool();
    });
    connect(m_framingCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this]() {
        const auto mode = static_cast<FramingMode>(m_framingCombo->currentData().toInt());
        if (m_onFraming) {
            m_onFraming(mode);
        }
    });
    connect(m_sendButton, &QPushButton::clicked, this, &SerialSessionView::sendCurrent);
    connect(m_sendEdit, &QLineEdit::returnPressed, this, [this]() {
        if (m_enterCheck->isChecked()) {
            sendCurrent();
        }
    });
    connect(m_sendEdit, &QLineEdit::textChanged, this, [this]() {
        if (m_enterCheck->isChecked()) {
            m_sendButton->setDefault(true);
        }
    });
}

void SerialSessionView::appendPlainText(const QString &text)
{
    if (text.isEmpty()) {
        return;
    }
    // A single giant block makes QPlainTextEdit lay out the whole string on
    // every change. Split into bounded lines; long payloads are display-only
    // anyway and the exact bytes remain in the capture file.
    QString chunked;
    chunked.reserve(text.size() + text.size() / 200 + 8);
    for (int offset = 0; offset < text.size(); offset += 200) {
        if (offset > 0) {
            chunked.append(QLatin1Char('\n'));
        }
        chunked.append(text.mid(offset, 200));
    }
    QTextCursor cursor = m_view->textCursor();
    const bool atEnd = m_view->verticalScrollBar()->value() >= m_view->verticalScrollBar()->maximum();
    cursor.movePosition(QTextCursor::End);
    cursor.insertText(chunked);
    if (atEnd) {
        m_view->verticalScrollBar()->setValue(m_view->verticalScrollBar()->maximum());
    }
}

void SerialSessionView::appendHexRecord(const StreamRecord &record)
{
    const QString direction = record.direction == Direction::Rx
        ? QStringLiteral("RX")
        : (record.direction == Direction::Tx ? QStringLiteral("TX") : QStringLiteral("SYS"));
    const QString stamp = QString::number(record.timestampNs / 1000000.0, 'f', 3);
    QString line = QStringLiteral("[%1] %2 %3 B\n").arg(stamp, direction).arg(record.length());
    if (!record.data.isEmpty()) {
        const QByteArray shown = record.data.left(512);
        line += QString::fromLatin1(shown.toHex(' '));
        if (shown.size() < record.data.size()) {
            line += QStringLiteral(" …（共 %1 B）").arg(record.data.size());
        }
        line += QLatin1Char('\n');
    } else if (!record.text.isEmpty()) {
        line += record.text + QLatin1Char('\n');
    }
    if (record.truncated) {
        line += QStringLiteral("（超长记录已截断显示）\n");
    }
    appendPlainText(line);
}

void SerialSessionView::appendRecords(const QList<StreamRecord> &records)
{
    // Display budget per worker batch (roughly 16 ms). The serial worker and
    // its capture file keep every byte; the widget must never try to render
    // megabytes of text at once.
    constexpr int kBatchBudget = 8192;
    QString output;
    for (const StreamRecord &record : records) {
        if (record.sessionId != m_sessionId) {
            continue;
        }
        QString piece;
        if (m_hex) {
            const QString direction = record.direction == Direction::Rx
                ? QStringLiteral("RX")
                : (record.direction == Direction::Tx ? QStringLiteral("TX")
                                                     : QStringLiteral("SYS"));
            const QString stamp = QString::number(record.timestampNs / 1000000.0, 'f', 3);
            piece = QStringLiteral("[%1] %2 %3 B\n").arg(stamp, direction).arg(record.length());
            if (!record.data.isEmpty()) {
                const QByteArray shown = record.data.left(512);
                piece += QString::fromLatin1(shown.toHex(' '));
                if (shown.size() < record.data.size()) {
                    piece += QStringLiteral(" …（共 %1 B）").arg(record.data.size());
                }
                piece += QLatin1Char('\n');
            } else if (!record.text.isEmpty()) {
                piece += record.text + QLatin1Char('\n');
            }
            if (record.truncated) {
                piece += QStringLiteral("（超长记录已截断显示）\n");
            }
        } else if (record.direction == Direction::Sys || record.kind == RecordKind::Notice) {
            piece = QStringLiteral("--- %1 ---\n").arg(record.text);
        } else {
            piece = record.text;
        }
        if (output.size() + piece.size() > kBatchBudget) {
            const int room = kBatchBudget - output.size();
            if (room > 0) {
                output += piece.left(room);
            }
            output += QStringLiteral("\n… 本批剩余显示已省略（数据已落盘）\n");
            break;
        }
        output += piece;
    }
    appendPlainText(output);
}

void SerialSessionView::appendNotice(const QString &text)
{
    appendPlainText(QStringLiteral("--- %1 ---\n").arg(text));
}

void SerialSessionView::applySnapshot(const SessionSnapshot &snapshot)
{
    m_header->setText(QStringLiteral("%1 · %2 · %3")
                          .arg(snapshot.config.displayName(), snapshot.config.describe(),
                               sessionStateText(snapshot.state)));
    QString stats = QStringLiteral("RX %1 B · TX %2 B · %3 B/s")
                        .arg(snapshot.rxBytes)
                        .arg(snapshot.txBytes)
                        .arg(snapshot.rateBytesPerSec);
    if (snapshot.droppedRecords > 0) {
        stats += QStringLiteral(" · 丢弃 %1 条").arg(snapshot.droppedRecords);
    }
    if (snapshot.capturing && !snapshot.capturePath.isEmpty()) {
        stats += QStringLiteral(" · 落盘 %1").arg(snapshot.capturePath);
    }
    if (!snapshot.error.isEmpty()) {
        stats += QStringLiteral(" · %1").arg(snapshot.error);
    }
    m_stats->setText(stats);
}

void SerialSessionView::sendCurrent()
{
    const QString text = m_sendEdit->text();
    QByteArray payload;
    if (m_hex) {
        QString compact = text;
        compact.remove(QRegularExpression(QStringLiteral("\\s+")));
        compact.remove(QRegularExpression(QStringLiteral("0[xX]")));
        if (compact.isEmpty() || compact.size() % 2 != 0
            || compact.contains(QRegularExpression(QStringLiteral("[^0-9A-Fa-f]")))) {
            appendPlainText(QStringLiteral("--- HEX 格式错误（需要偶数个十六进制字符） ---\n"));
            return;
        }
        payload = QByteArray::fromHex(compact.toLatin1());
    } else {
        payload = text.toUtf8();
        if (m_enterCheck->isChecked()) {
            payload.append("\r\n");
        }
    }
    if (payload.isEmpty()) {
        return;
    }
    if (m_onSend) {
        m_onSend(payload);
    }
    m_sendEdit->clear();
}

} // namespace egt::serial
