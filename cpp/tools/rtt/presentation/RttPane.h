#pragma once

#include "application/RttDtos.h"
#include "application/RttFacade.h"

#include <QByteArray>
#include <QHash>
#include <QWidget>

#include <deque>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTableWidget;
class QTimer;

namespace egt::rtt {

/// The dockable pane of the RTT tool: GDB Server, scan, channels, terminal,
/// send line.
///
/// Everything that touches data goes through the injected ``RttApi``; this
/// widget never opens a socket, never parses the control block and never
/// touches infrastructure. ``connect`` / ``scan`` only run from the user's own
/// clicks.
///
/// The terminal remembers a bounded history of raw up-channel events so
/// switching the display channel (or the text/hex format) redraws the recent
/// past instead of starting empty. The history is display-only: counters stay
/// accurate.
class RttPane : public QWidget {
    Q_OBJECT
public:
    static constexpr int MaxTerminalBlocks = 5000;
    static constexpr int MaxTerminalChars = 200000;
    static constexpr int MaxHistoryEvents = 5000;
    static constexpr int MaxHistoryBytes = 1 << 20;
    static constexpr int NoticeMs = 5000;
    static constexpr int AllChannels = -1;

    explicit RttPane(RttApi *api, QWidget *parent = nullptr);

    RttSnapshot snapshot() const;
    void rebuild();
    /// Drop the facade pointer (the module is deactivating). Slots become
    /// no-ops; snapshots and terminal content stay readable.
    void detachApi();

public slots:
    void applySnapshot(const RttSnapshot &snapshot);
    void applyStats(const RttSnapshot &snapshot);
    void applyData(const RttDataEvent &event);
    void applyLog(const RttLogEvent &event);
    void showOverflow(int dropped);

private slots:
    void onConnectClicked();
    void onDisconnectClicked();
    void onScanClicked();
    void onScanPresetActivated(int index);
    void onScanRangeEdited();
    void onStreamClicked();
    void onDisplayChanged();
    void onDisplayChannelChanged();
    void onClearClicked();
    void onSendClicked();
    void onChannelClicked(int row, int column);

private:
    struct HistoryEntry {
        int channel = 0;
        qint64 timestampNs = 0;
        QByteArray data;
    };

    void buildUi();
    void refreshControls(const RttSnapshot &snapshot);
    void refreshEmpty(const RttSnapshot &snapshot);
    void rebuildChannelTable(const RttSnapshot &snapshot);
    void syncDisplayChannels(const RttSnapshot &snapshot);
    void syncScanPreset();

    void remember(const RttDataEvent &event);
    void redrawTerminal();
    int renderedSize(const HistoryEntry &entry) const;
    bool accepts(int channel) const;
    void makeRoom(int incoming);
    void renderEvent(int channel, qint64 timestampNs, const QByteArray &data, bool makeRoom);
    QString decodeIncremental(int channel, const QByteArray &data);
    void insertStreamText(const QString &text, qint64 timestampNs);
    void scrollToEnd();
    void clearTerminal();

    void showError(const QString &message, bool fromSnapshot = false);
    void showNotice(const QString &message);

    RttApi *m_api = nullptr;
    RttSnapshot m_snapshot;
    QVector<RttChannelInfo> m_shownUp;
    QVector<RttChannelInfo> m_shownDown;
    QHash<int, QByteArray> m_pendingDecode;
    bool m_atLineStart = true;
    bool m_errorFromSnapshot = false;

    std::deque<HistoryEntry> m_history;
    qint64 m_historyBytes = 0;
    bool m_historyTrimNoted = false;
    int m_displayChannel = AllChannels;
    int m_desiredDisplayChannel = AllChannels;
    bool m_syncing = false;

    QLineEdit *m_hostEdit = nullptr;
    QSpinBox *m_portSpin = nullptr;
    QPushButton *m_connectButton = nullptr;
    QPushButton *m_disconnectButton = nullptr;
    QComboBox *m_scanPresetCombo = nullptr;
    QLineEdit *m_scanStartEdit = nullptr;
    QLineEdit *m_scanSizeEdit = nullptr;
    QPushButton *m_scanButton = nullptr;
    QPushButton *m_streamButton = nullptr;
    QLabel *m_serverHint = nullptr;
    QLabel *m_statusLabel = nullptr;
    QLabel *m_emptyLabel = nullptr;
    QLabel *m_statsLabel = nullptr;
    QTableWidget *m_channelTable = nullptr;
    QComboBox *m_displayCombo = nullptr;
    QComboBox *m_channelFilterCombo = nullptr;
    QCheckBox *m_timestampCheck = nullptr;
    QCheckBox *m_autoscrollCheck = nullptr;
    QPushButton *m_clearButton = nullptr;
    QPlainTextEdit *m_terminal = nullptr;
    QSpinBox *m_sendChannelSpin = nullptr;
    QComboBox *m_sendFormatCombo = nullptr;
    QLineEdit *m_sendEdit = nullptr;
    QPushButton *m_sendButton = nullptr;
    QLabel *m_noticeLabel = nullptr;
    QLabel *m_errorLabel = nullptr;
    QTimer *m_noticeTimer = nullptr;
};

} // namespace egt::rtt
