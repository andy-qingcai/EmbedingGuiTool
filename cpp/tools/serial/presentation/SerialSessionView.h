#pragma once

#include "tools/serial/application/SerialApi.h"

#include <QWidget>

#include <deque>
#include <functional>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTimer;
class Settings;

namespace egt::serial {

/// One visible session column: framing/hex controls, bounded RX/TX view,
/// per-session send box and counters. It never talks to a port; every action
/// is forwarded to the injected facade through callbacks.
class SerialSessionView : public QWidget {
public:
    using FramingCallback = std::function<void(FramingMode)>;
    using SendCallback = std::function<void(const QByteArray &)>;
    using CloseCallback = std::function<void()>;
    using CaptureCallback = std::function<void(bool)>;

    SerialSessionView(QString sessionId, SerialConfig config, FramingMode initialFraming,
                      FramingCallback onFraming, SendCallback onSend, CloseCallback onClose,
                      CaptureCallback onCapture, Settings *settings, QWidget *parent = nullptr);

    QString sessionId() const { return m_sessionId; }
    void appendRecords(const QList<StreamRecord> &records);
    void appendNotice(const QString &text);
    void applySnapshot(const SessionSnapshot &snapshot);
    /// Freeze only the display; the port keeps receiving and the capture file
    /// keeps recording. Records that arrive while paused are counted, not
    /// buffered, so the widget stays bounded.
    void setPaused(bool paused);
    bool isPaused() const { return m_paused; }
    /// Called after the local pause state changes, so the owning module can
    /// freeze cooperating views (the plot) too.
    void setPauseCallback(std::function<void(bool)> callback);

    /// Reveal the record nearest `timestampNs`: select it, scroll it to the
    /// centre and paint a temporary highlight. False when that record is not
    /// retained any more.
    bool highlightAt(qint64 timestampNs);
    void clearHighlight();

private:
    void appendPlainText(const QString &text);
    static QString chunkedForDisplay(const QString &text);
    void insertDisplayText(const QString &chunked);
    void appendHexRecord(const StreamRecord &record);
    void sendCurrent();
    void sendPayload(const QString &text, bool hex);
    void sendQuickCommand();
    void saveQuickCommand();
    void deleteQuickCommand();
    void loadQuickCommands();
    void persistQuickCommands();
    void updateQuickButtons();
    void updatePauseButton();
    void flushPausedRecords();

    struct TextAnchor {
        qint64 timestampNs = 0;
        /// Block number in the never-evicted coordinate space. Subtracting
        /// m_totalEvicted gives the current document block.
        quint64 absoluteBlock = 0;
        int blocks = 1;
    };

    QString m_sessionId;
    SerialConfig m_config;
    FramingCallback m_onFraming;
    SendCallback m_onSend;
    CloseCallback m_onClose;
    CaptureCallback m_onCapture;
    std::function<void(bool)> m_onPause;
    Settings *m_settings = nullptr;

    QComboBox *m_framingCombo = nullptr;
    QComboBox *m_modeCombo = nullptr;
    QComboBox *m_sendModeCombo = nullptr;
    QComboBox *m_quickCombo = nullptr;
    QCheckBox *m_captureCheck = nullptr;
    QPushButton *m_quickSendButton = nullptr;
    QPushButton *m_saveCommandButton = nullptr;
    QPushButton *m_deleteCommandButton = nullptr;
    QCheckBox *m_enterCheck = nullptr;
    QPushButton *m_sendButton = nullptr;
    QPushButton *m_pauseButton = nullptr;
    QPushButton *m_closeButton = nullptr;
    QLineEdit *m_sendEdit = nullptr;
    QPlainTextEdit *m_view = nullptr;
    QTimer *m_highlightTimer = nullptr;
    std::deque<TextAnchor> m_textAnchors;
    /// Newlines ever inserted (the document's never-evicted block coordinate).
    quint64 m_totalInsertedBlocks = 0;
    quint64 m_totalEvicted = 0;
    bool m_restoreToEndOnClear = false;
    bool m_highlightActive = false;
    QLabel *m_header = nullptr;
    QLabel *m_stats = nullptr;
    bool m_hex = false;
    bool m_paused = false;
    bool m_sessionClosed = false;
    quint64 m_pausedRecords = 0;
    quint64 m_pausedBytes = 0;
    std::deque<StreamRecord> m_pausedPending;
    quint64 m_pausedPendingBytes = 0;
    quint64 m_pausedDroppedRecords = 0;
    quint64 m_pausedDroppedBytes = 0;
};

} // namespace egt::serial
