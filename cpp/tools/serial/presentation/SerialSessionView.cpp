#include "tools/serial/presentation/SerialSessionView.h"

#include "core/Settings.h"
#include "tools/serial/domain/SerialConfig.h"

#include <QCheckBox>
#include <QColor>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QComboBox>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>
#include <QTextEdit>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace egt::serial {

SerialSessionView::SerialSessionView(QString sessionId, SerialConfig config,
                                     FramingMode initialFraming,
                                     FramingCallback onFraming, SendCallback onSend,
                                     CloseCallback onClose, CaptureCallback onCapture,
                                     Settings *settings, QWidget *parent)
    : QWidget(parent),
      m_sessionId(std::move(sessionId)),
      m_config(std::move(config)),
      m_onFraming(std::move(onFraming)),
      m_onSend(std::move(onSend)),
      m_onClose(std::move(onClose)),
      m_onCapture(std::move(onCapture)), m_settings(settings)
{
    m_header = new QLabel(this);
    m_header->setText(QStringLiteral("%1 · %2").arg(m_config.displayName(), m_config.describe()));
    m_closeButton = new QPushButton(QStringLiteral("关闭"), this);
    m_closeButton->setObjectName(QStringLiteral("serial.close"));
    m_framingCombo = new QComboBox(this);
    m_framingCombo->addItem(QStringLiteral("按块"), static_cast<int>(FramingMode::Chunk));
    m_framingCombo->addItem(QStringLiteral("按行"), static_cast<int>(FramingMode::Line));
    m_framingCombo->setCurrentIndex(initialFraming == FramingMode::Line ? 1 : 0);
    m_modeCombo = new QComboBox(this);
    m_modeCombo->addItem(QStringLiteral("文本"), false);
    m_modeCombo->addItem(QStringLiteral("HEX"), true);
    m_captureCheck = new QCheckBox(QStringLiteral("本会话落盘"), this);
    m_captureCheck->setObjectName(QStringLiteral("serial.capture"));
    m_captureCheck->setToolTip(QStringLiteral("本会话的原始字节与收发日志写入 sessions/"));
    m_pauseButton = new QPushButton(QStringLiteral("暂停"), this);
    m_pauseButton->setObjectName(QStringLiteral("serial.pause"));
    m_pauseButton->setCheckable(true);
    m_pauseButton->setToolTip(
        QStringLiteral("只暂停文本显示；串口继续接收并落盘，便于滚动查看已有数据"));

    auto *head = new QHBoxLayout();
    head->addWidget(m_header, 1);
    head->addWidget(new QLabel(QStringLiteral("分帧"), this));
    head->addWidget(m_framingCombo);
    head->addWidget(m_modeCombo);
    head->addWidget(m_captureCheck);
    head->addWidget(m_pauseButton);
    head->addWidget(m_closeButton);

    m_view = new QPlainTextEdit(this);
    m_view->setReadOnly(true);
    m_view->setMaximumBlockCount(20000);
    m_view->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_view->setPlaceholderText(QStringLiteral("等待数据…"));

    m_sendEdit = new QLineEdit(this);
    m_sendEdit->setPlaceholderText(QStringLiteral("输入要发送的文本或 HEX（如 01 03 00 00）"));
    m_sendModeCombo = new QComboBox(this);
    m_sendModeCombo->setObjectName(QStringLiteral("serial.sendMode"));
    m_sendModeCombo->addItem(QStringLiteral("字符"), false);
    m_sendModeCombo->addItem(QStringLiteral("HEX"), true);
    m_enterCheck = new QCheckBox(QStringLiteral("回车发送"), this);
    m_enterCheck->setChecked(true);
    m_sendButton = new QPushButton(QStringLiteral("发送"), this);
    auto *sendRow = new QHBoxLayout();
    sendRow->addWidget(new QLabel(QStringLiteral("发送"), this));
    sendRow->addWidget(m_sendModeCombo);
    sendRow->addWidget(m_sendEdit, 1);
    sendRow->addWidget(m_enterCheck);
    sendRow->addWidget(m_sendButton);

    m_quickCombo = new QComboBox(this);
    m_quickCombo->setObjectName(QStringLiteral("serial.quick"));
    m_quickCombo->setMinimumWidth(220);
    m_quickSendButton = new QPushButton(QStringLiteral("快捷发送"), this);
    m_saveCommandButton = new QPushButton(QStringLiteral("保存当前"), this);
    m_saveCommandButton->setObjectName(QStringLiteral("serial.saveQuick"));
    m_saveCommandButton->setToolTip(QStringLiteral("把发送框内容按当前发送方式存为快捷指令"));
    m_deleteCommandButton = new QPushButton(QStringLiteral("删除"), this);
    auto *quickRow = new QHBoxLayout();
    quickRow->addWidget(new QLabel(QStringLiteral("快捷指令"), this));
    quickRow->addWidget(m_quickCombo, 1);
    quickRow->addWidget(m_quickSendButton);
    quickRow->addWidget(m_saveCommandButton);
    quickRow->addWidget(m_deleteCommandButton);

    m_stats = new QLabel(QStringLiteral("RX 0 B · TX 0 B"), this);
    auto *layout = new QVBoxLayout(this);
    layout->addLayout(head);
    layout->addWidget(m_view, 1);
    layout->addLayout(sendRow);
    layout->addLayout(quickRow);
    layout->addWidget(m_stats);

    connect(m_pauseButton, &QPushButton::toggled, this,
            [this](bool paused) { setPaused(paused); });
    connect(m_closeButton, &QPushButton::clicked, this, [this]() {
        if (m_onClose) {
            m_onClose();
        }
    });
    connect(m_captureCheck, &QCheckBox::toggled, this, [this](bool enabled) {
        if (m_onCapture) {
            m_onCapture(enabled);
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
    connect(m_quickSendButton, &QPushButton::clicked, this,
            &SerialSessionView::sendQuickCommand);
    connect(m_saveCommandButton, &QPushButton::clicked, this,
            &SerialSessionView::saveQuickCommand);
    connect(m_deleteCommandButton, &QPushButton::clicked, this,
            &SerialSessionView::deleteQuickCommand);
    connect(m_quickCombo, qOverload<int>(&QComboBox::activated), this, [this](int) {
        sendQuickCommand();
    });
    connect(m_quickCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this](int) { updateQuickButtons(); });
    loadQuickCommands();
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

QString SerialSessionView::chunkedForDisplay(const QString &text)
{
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
    return chunked;
}

void SerialSessionView::insertDisplayText(const QString &chunked)
{
    if (chunked.isEmpty()) {
        return;
    }
    const int before = m_view->blockCount();
    const int added = chunked.count(QLatin1Char('\n'));
    QTextCursor cursor = m_view->textCursor();
    const bool atEnd =
        m_view->verticalScrollBar()->value() >= m_view->verticalScrollBar()->maximum();
    cursor.movePosition(QTextCursor::End);
    cursor.insertText(chunked);
    const int after = m_view->blockCount();
    m_totalInsertedBlocks += static_cast<quint64>(std::max(0, added));
    // QPlainTextEdit's maximumBlockCount drops blocks from the front. Only
    // count an eviction once the document was already at the cap: below it,
    // a trailing newline may not increase blockCount() yet, which would look
    // like a drop but is not one.
    const int maxBlocks = m_view->maximumBlockCount();
    if (maxBlocks > 0 && before + added > maxBlocks) {
        m_totalEvicted += static_cast<quint64>(std::max(0, before + added - after));
    }
    if (atEnd) {
        m_view->verticalScrollBar()->setValue(m_view->verticalScrollBar()->maximum());
    }
}

void SerialSessionView::appendPlainText(const QString &text)
{
    if (text.isEmpty()) {
        return;
    }
    insertDisplayText(chunkedForDisplay(text));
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

void SerialSessionView::setPauseCallback(std::function<void(bool)> callback)
{
    m_onPause = std::move(callback);
}

void SerialSessionView::setPaused(bool paused)
{
    if (m_paused == paused) {
        return;
    }
    m_paused = paused;
    if (paused) {
        m_pausedRecords = 0;
        m_pausedBytes = 0;
        m_pausedDroppedRecords = 0;
        m_pausedDroppedBytes = 0;
        m_pausedPending.clear();
        m_pausedPendingBytes = 0;
        appendNotice(QStringLiteral("显示已暂停；串口仍在接收并落盘，绘图同时冻结"));
    } else {
        const quint64 received = m_pausedRecords;
        const quint64 receivedBytes = m_pausedBytes;
        const quint64 dropped = m_pausedDroppedRecords;
        const quint64 droppedBytes = m_pausedDroppedBytes;
        flushPausedRecords();
        QString notice =
            QStringLiteral("已补显示暂停期间 %1 条 / %2 B").arg(received).arg(receivedBytes);
        if (dropped > 0) {
            notice += QStringLiteral("；缓冲区上限丢弃 %1 条 / %2 B（完整数据已落盘）")
                          .arg(dropped)
                          .arg(droppedBytes);
        }
        appendNotice(notice);
    }
    updatePauseButton();
    if (m_onPause) {
        m_onPause(paused);
    }
}

void SerialSessionView::flushPausedRecords()
{
    std::deque<StreamRecord> pending;
    pending.swap(m_pausedPending);
    m_pausedPendingBytes = 0;
    if (pending.empty()) {
        return;
    }
    // Feed the normal append path in display-sized chunks so a long pause does
    // not build one giant QTextBlock or one enormous insert.
    QList<StreamRecord> batch;
    int estimate = 0;
    for (const StreamRecord &record : pending) {
        const int cost = 128 + record.data.size() * 4 + record.text.size();
        if (!batch.isEmpty() && estimate + cost > 6000) {
            appendRecords(batch);
            batch.clear();
            estimate = 0;
        }
        batch.append(record);
        estimate += cost;
    }
    if (!batch.isEmpty()) {
        appendRecords(batch);
    }
}

void SerialSessionView::updatePauseButton()
{
    if (m_pauseButton == nullptr) {
        return;
    }
    const QSignalBlocker blocker(m_pauseButton);
    m_pauseButton->setChecked(m_paused);
    m_pauseButton->setText(m_paused ? QStringLiteral("继续") : QStringLiteral("暂停"));
    m_pauseButton->setEnabled(!m_sessionClosed);
}

void SerialSessionView::appendRecords(const QList<StreamRecord> &records)
{
    // Display budget per worker batch (roughly 16 ms). The serial worker and
    // its capture file keep every byte; the widget must never try to render
    // megabytes of text at once.
    constexpr int kBatchBudget = 8192;
    constexpr size_t kMaxAnchors = 20000;
    constexpr size_t kMaxPausedRecords = 20000;
    constexpr quint64 kMaxPausedBytes = 4 * 1024 * 1024;
    if (m_paused) {
        for (const StreamRecord &record : records) {
            if (record.sessionId != m_sessionId) {
                continue;
            }
            const quint64 cost =
                static_cast<quint64>(record.data.size() + record.text.size());
            ++m_pausedRecords;
            m_pausedBytes += cost;
            m_pausedPending.push_back(record);
            m_pausedPendingBytes += cost;
            while (!m_pausedPending.empty()
                   && (m_pausedPending.size() > kMaxPausedRecords
                       || m_pausedPendingBytes > kMaxPausedBytes)) {
                const StreamRecord &dropped = m_pausedPending.front();
                const quint64 droppedCost =
                    static_cast<quint64>(dropped.data.size() + dropped.text.size());
                m_pausedPendingBytes -= std::min(m_pausedPendingBytes, droppedCost);
                ++m_pausedDroppedRecords;
                m_pausedDroppedBytes += droppedCost;
                m_pausedPending.pop_front();
            }
        }
        return;
    }
    struct PendingAnchor {
        qint64 timestampNs = 0;
        quint64 absoluteBlock = 0;
        int blocks = 1;
    };
    const quint64 baseBlock = m_totalInsertedBlocks;
    int addedBlocks = 0;
    QList<PendingAnchor> pending;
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
        const QString shown = chunkedForDisplay(piece);
        if (output.size() + shown.size() > kBatchBudget) {
            const int room = kBatchBudget - output.size();
            if (room > 0) {
                output += shown.left(room);
            }
            output += QStringLiteral("\n… 本批剩余显示已省略（数据已落盘）\n");
            break;
        }
        const int blocks = shown.count(QLatin1Char('\n'));
        if (blocks > 0 && record.direction == Direction::Rx
            && record.kind != RecordKind::Notice && record.timestampNs > 0) {
            pending.append({record.timestampNs,
                            baseBlock + static_cast<quint64>(addedBlocks), blocks});
        }
        output += shown;
        addedBlocks += blocks;
    }
    if (!output.isEmpty()) {
        insertDisplayText(output);
    }
    // Absolute block numbers survive later appends; m_totalEvicted (updated by
    // insertDisplayText) shifts them when max-block eviction removes history.
    for (const PendingAnchor &anchor : pending) {
        m_textAnchors.push_back({anchor.timestampNs, anchor.absoluteBlock, anchor.blocks});
    }
    while (m_textAnchors.size() > kMaxAnchors) {
        m_textAnchors.pop_front();
    }
}

bool SerialSessionView::highlightAt(qint64 timestampNs)
{
    if (m_view == nullptr || m_textAnchors.empty()) {
        return false;
    }
    auto it = std::lower_bound(m_textAnchors.cbegin(), m_textAnchors.cend(), timestampNs,
                               [](const TextAnchor &anchor, qint64 value) {
                                   return anchor.timestampNs < value;
                               });
    if (it == m_textAnchors.cend()) {
        --it;
    } else if (it != m_textAnchors.cbegin()) {
        const auto previous = it - 1;
        if (timestampNs - previous->timestampNs <= it->timestampNs - timestampNs) {
            it = previous;
        }
    }
    const int blockCount = m_view->blockCount();
    const qint64 shifted =
        static_cast<qint64>(it->absoluteBlock) - static_cast<qint64>(m_totalEvicted);
    if (shifted < 0 || shifted >= blockCount) {
        return false; // the record was evicted with the oldest blocks
    }
    const int firstNumber = static_cast<int>(shifted);
    const int lastNumber = std::min(firstNumber + std::max(1, it->blocks) - 1,
                                    blockCount - 1);
    QTextDocument *document = m_view->document();
    const QTextBlock first = document->findBlockByNumber(firstNumber);
    const QTextBlock last = document->findBlockByNumber(lastNumber);
    if (!first.isValid() || !last.isValid()) {
        return false;
    }
    QTextCursor cursor(first);
    cursor.movePosition(QTextCursor::StartOfBlock);
    QTextCursor end = QTextCursor(last);
    end.movePosition(QTextCursor::EndOfBlock);
    if (end.position() > cursor.position()) {
        cursor.setPosition(end.position(), QTextCursor::KeepAnchor);
    }
    if (!m_highlightActive) {
        // Remember the normal "following the newest line" state only when a
        // new hover starts, not on every mouse move within the same highlight.
        m_restoreToEndOnClear =
            m_view->verticalScrollBar()->value() >= m_view->verticalScrollBar()->maximum();
        m_highlightActive = true;
    }
    m_view->setTextCursor(cursor);
    m_view->centerCursor();
    QTextEdit::ExtraSelection selection;
    selection.cursor = cursor;
    selection.format.setBackground(QColor(0xFF, 0xD5, 0x4F));
    selection.format.setForeground(QColor(0x1A, 0x1A, 0x1A));
    m_view->setExtraSelections({selection});
    if (m_highlightTimer == nullptr) {
        m_highlightTimer = new QTimer(this);
        m_highlightTimer->setSingleShot(true);
        connect(m_highlightTimer, &QTimer::timeout, this,
                [this]() { m_view->setExtraSelections({}); });
    }
    m_highlightTimer->start(1400);
    return true;
}

void SerialSessionView::clearHighlight()
{
    if (m_highlightTimer != nullptr) {
        m_highlightTimer->stop();
    }
    if (m_view != nullptr) {
        m_view->setExtraSelections({});
        if (m_restoreToEndOnClear) {
            m_view->verticalScrollBar()->setValue(m_view->verticalScrollBar()->maximum());
        }
    }
    m_restoreToEndOnClear = false;
    m_highlightActive = false;
}

void SerialSessionView::appendNotice(const QString &text)
{
    appendPlainText(QStringLiteral("--- %1 ---\n").arg(text));
}

void SerialSessionView::applySnapshot(const SessionSnapshot &snapshot)
{
    m_sessionClosed =
        snapshot.state == SessionState::Closed || snapshot.state == SessionState::Error;
    if (m_sessionClosed) {
        clearHighlight();
    }
    m_closeButton->setText(m_sessionClosed ? QStringLiteral("关闭面板")
                                           : QStringLiteral("关闭"));
    updatePauseButton();
    m_header->setText(QStringLiteral("%1 · %2 · %3")
                          .arg(snapshot.config.displayName(), snapshot.config.describe(),
                               sessionStateText(snapshot.state)));
    {
        const QSignalBlocker blocker(m_captureCheck);
        m_captureCheck->setChecked(snapshot.capturing);
    }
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

void SerialSessionView::sendPayload(const QString &text, bool hex)
{
    QByteArray payload;
    if (hex) {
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
}

void SerialSessionView::sendCurrent()
{
    sendPayload(m_sendEdit->text(), m_sendModeCombo->currentData().toBool());
    m_sendEdit->clear();
}

void SerialSessionView::sendQuickCommand()
{
    const QVariantMap command = m_quickCombo->currentData().toMap();
    if (command.isEmpty()) {
        return;
    }
    sendPayload(command.value(QStringLiteral("text")).toString(),
                command.value(QStringLiteral("hex")).toBool());
}

void SerialSessionView::loadQuickCommands()
{
    m_quickCombo->clear();
    if (m_settings == nullptr) {
        updateQuickButtons();
        return;
    }
    const QByteArray raw =
        m_settings->stringValue(QStringLiteral("serial/quickCommands")).toUtf8();
    const QJsonDocument document = QJsonDocument::fromJson(raw);
    for (const QJsonValue &value : document.array()) {
        const QJsonObject object = value.toObject();
        const QString text = object.value(QStringLiteral("text")).toString();
        if (text.isEmpty()) {
            continue;
        }
        const bool hex = object.value(QStringLiteral("hex")).toBool();
        const QString label = (hex ? QStringLiteral("[HEX] ") : QStringLiteral("[字符] ")) + text;
        m_quickCombo->addItem(label, QVariantMap{{QStringLiteral("text"), text},
                                                 {QStringLiteral("hex"), hex}});
    }
    updateQuickButtons();
}

void SerialSessionView::persistQuickCommands()
{
    if (m_settings == nullptr) {
        return;
    }
    QJsonArray array;
    for (int index = 0; index < m_quickCombo->count(); ++index) {
        const QVariantMap command = m_quickCombo->itemData(index).toMap();
        if (command.isEmpty()) {
            continue;
        }
        array.append(QJsonObject{{QStringLiteral("text"),
                                  command.value(QStringLiteral("text")).toString()},
                                 {QStringLiteral("hex"),
                                  command.value(QStringLiteral("hex")).toBool()}});
    }
    m_settings->setValue(QStringLiteral("serial/quickCommands"),
                         QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
}

void SerialSessionView::saveQuickCommand()
{
    const QString text = m_sendEdit->text();
    if (text.isEmpty()) {
        return;
    }
    const bool hex = m_sendModeCombo->currentData().toBool();
    const QString label = (hex ? QStringLiteral("[HEX] ") : QStringLiteral("[字符] ")) + text;
    for (int index = 0; index < m_quickCombo->count(); ++index) {
        const QVariantMap existing = m_quickCombo->itemData(index).toMap();
        if (existing.value(QStringLiteral("text")).toString() == text
            && existing.value(QStringLiteral("hex")).toBool() == hex) {
            m_quickCombo->setCurrentIndex(index);
            persistQuickCommands();
            return;
        }
    }
    m_quickCombo->addItem(label, QVariantMap{{QStringLiteral("text"), text},
                                             {QStringLiteral("hex"), hex}});
    m_quickCombo->setCurrentIndex(m_quickCombo->count() - 1);
    persistQuickCommands();
    updateQuickButtons();
}

void SerialSessionView::deleteQuickCommand()
{
    if (m_quickCombo->count() == 0 || m_quickCombo->currentIndex() < 0) {
        return;
    }
    m_quickCombo->removeItem(m_quickCombo->currentIndex());
    persistQuickCommands();
    updateQuickButtons();
}

void SerialSessionView::updateQuickButtons()
{
    const bool hasCommand = m_quickCombo->count() > 0
        && !m_quickCombo->currentData().toMap().isEmpty();
    m_quickSendButton->setEnabled(hasCommand);
    m_deleteCommandButton->setEnabled(hasCommand);
}

} // namespace egt::serial
