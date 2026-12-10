#pragma once

#include "tools/socket/application/dtos.h"
#include "tools/socket/application/facade.h"

#include <QWidget>

#include <functional>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;

namespace egt::socket {

/// The socket debugger pane: mode/address controls, log, send box, status.
///
/// All requests go through the injected NetApi; every call that can throw is
/// wrapped so nothing escapes a Qt slot. The pane never opens a socket by
/// itself and never reads the network: it composes an endpoint on a button
/// click and renders the events the module forwards.
class SocketPane final : public QWidget {
    Q_OBJECT
public:
    explicit SocketPane(NetApi *api, QWidget *parent = nullptr);
    ~SocketPane() override = default;

    /// Called when the pane's 新建连接 button is used.
    void setNewConnectionHandler(std::function<void()> handler);
    /// Called (queued) when the pane's 关闭面板 button is used.
    void setCloseHandler(std::function<void()> handler);

    /// Stop talking to the service (the module is tearing the connection down).
    void detachApi();

    NetSnapshot snapshot() const { return m_snapshot; }
    DisplayFormat displayFormat() const;
    /// Select the receive format and re-render the retained log.
    void setDisplayFormat(DisplayFormat format);
    bool showTimestamp() const;

    // Widgets exposed for the module/tests; the pane owns them.
    QComboBox *modeCombo() const { return m_modeCombo; }
    QLineEdit *hostEdit() const { return m_hostEdit; }
    QSpinBox *portSpin() const { return m_portSpin; }
    QPushButton *actionButton() const { return m_actionButton; }
    QPushButton *disconnectButton() const { return m_disconnectButton; }
    QPushButton *newButton() const { return m_newButton; }
    QPushButton *closeButton() const { return m_closeButton; }
    QLabel *badge() const { return m_badge; }
    QLabel *statusLabel() const { return m_statusLabel; }
    QLabel *errorLabel() const { return m_errorLabel; }
    QPlainTextEdit *receiveView() const { return m_receiveView; }
    QPlainTextEdit *sendEdit() const { return m_sendEdit; }
    QPushButton *sendButton() const { return m_sendButton; }
    QCheckBox *timestampCheckbox() const { return m_timestampCheckbox; }
    QCheckBox *autoScrollCheckbox() const { return m_autoScrollCheckbox; }
    QComboBox *displayCombo() const { return m_displayCombo; }
    QComboBox *sendFormatCombo() const { return m_sendFormatCombo; }
    QComboBox *endingCombo() const { return m_endingCombo; }

public slots:
    /// Append one log line and render it in the current format.
    void applyMessage(const egt::socket::NetMessage &message);
    /// Apply state, endpoint, counters and the last error (idempotent).
    void applySnapshot(const egt::socket::NetSnapshot &snapshot);
    /// Say that the display bridge lost events (the data itself was never queued).
    void showOverflow(int dropped);
    /// Clear the visible log and the buffer (cumulative RX/TX counters stay).
    void clearLog();

private slots:
    void onModeChanged(int index);
    void onAction();
    void onDisconnect();
    void onSend();
    void onNewConnection();
    void onClosePane();
    void onDisplayChanged(int index);
    void onRenderOptionChanged();
    void onAutoScrollToggled(bool checked);

private:
    NetMode currentMode() const;
    QByteArray buildPayload() const;
    void showError(const QString &message);
    void appendLine(const QString &text);
    void rerenderAll();
    void applyEnabled();
    void updateBadge();
    void updateStatus();

    NetApi *m_api = nullptr;
    std::function<void()> m_newConnectionHandler;
    std::function<void()> m_closeHandler;
    MessageBuffer m_buffer;
    DisplayFormat m_display = DisplayFormat::Text;
    NetSnapshot m_snapshot;

    QComboBox *m_modeCombo = nullptr;
    QLineEdit *m_hostEdit = nullptr;
    QSpinBox *m_portSpin = nullptr;
    QPushButton *m_actionButton = nullptr;
    QPushButton *m_disconnectButton = nullptr;
    QLabel *m_badge = nullptr;
    QComboBox *m_displayCombo = nullptr;
    QCheckBox *m_timestampCheckbox = nullptr;
    QCheckBox *m_autoScrollCheckbox = nullptr;
    QPushButton *m_newButton = nullptr;
    QPushButton *m_closeButton = nullptr;
    QPushButton *m_clearButton = nullptr;
    QPlainTextEdit *m_receiveView = nullptr;
    QComboBox *m_sendFormatCombo = nullptr;
    QComboBox *m_endingCombo = nullptr;
    QPushButton *m_sendButton = nullptr;
    QPlainTextEdit *m_sendEdit = nullptr;
    QLabel *m_statusLabel = nullptr;
    QLabel *m_errorLabel = nullptr;
};

} // namespace egt::socket
