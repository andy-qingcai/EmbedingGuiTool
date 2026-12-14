#pragma once

#include "application/DebugDtos.h"
#include "application/DebugFacade.h"

#include <QWidget>

class Settings;

class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTableWidget;
class QTimer;

namespace egt::debug {

/// The GDB debug pane: server address, execution controls, registers, memory,
/// breakpoints, an optional ELF symbol/source-location layer and a monitor
/// command log.
///
/// Everything data-related goes through the injected ``DebugApi``; this widget
/// never opens a socket, never parses an RSP packet and never reads the ELF
/// file itself. Every action is user-triggered. Constructing the pane reads
/// ``debug/*`` settings but writes nothing, opens nothing and connects nowhere;
/// loading an ELF stays an explicit button action.
class DebugPane final : public QWidget {
    Q_OBJECT
public:
    static constexpr int DefaultMemoryLength = 64;
    static constexpr int NoticeMs = 5000;
    static constexpr int LogBlockLimit = 2000;

    explicit DebugPane(DebugApi *api, Settings *settings = nullptr, QWidget *parent = nullptr);

    DebugSnapshot snapshot() const;
    /// Drop the facade pointer (the module is deactivating). Slots become
    /// no-ops; the last snapshot stays readable.
    void detachApi();
    /// Drop the settings pointer before the owner releases it. No slot may
    /// write settings after this call.
    void detachSettings();

public slots:
    void applySnapshot(const egt::debug::DebugSnapshot &snapshot);
    void applyLog(const egt::debug::DebugLogEvent &event);
    void showOverflow(int dropped);

private slots:
    void onConnectClicked();
    void onDisconnectClicked();
    void onHaltClicked();
    void onResumeClicked();
    void onStepClicked();
    void onResetClicked();
    void onRefreshRegistersClicked();
    void onReadMemoryClicked();
    void onWriteMemoryClicked();
    void onAddBreakpointClicked();
    void onRemoveBreakpointClicked();
    void onBreakpointSelectionChanged();
    void onMonitorSendClicked();
    void onLoadElfClicked();
    void onClearElfClicked();
    void onSymbolSearchClicked();
    void onSymbolSelectionChanged();
    void onSymbolBreakpointClicked();

private:
    void buildUi();
    void loadSettings();
    void refreshControls();
    void fillRegisters();
    void fillBreakpoints();
    void refreshSymbols();
    void updateSymbolStatus();
    void updatePcLabel();
    void showStatus();
    void setError(const QString &message);
    void clearError();
    void showNotice(const QString &message);

    void persistConnection();
    void persistMemory();
    void persistBreakpoint();
    void persistMonitor();
    void persistElf();
    bool addressFromEdit(QLineEdit *edit, quint64 *value);
    bool selectedBreakpoint(quint64 *address, bool *hardware) const;

    DebugApi *m_api = nullptr;
    Settings *m_settings = nullptr;
    DebugSnapshot m_snapshot;

    QLineEdit *m_hostEdit = nullptr;
    QSpinBox *m_portSpin = nullptr;
    QPushButton *m_connectButton = nullptr;
    QPushButton *m_disconnectButton = nullptr;
    QLabel *m_statusLabel = nullptr;
    QLabel *m_hintLabel = nullptr;

    QPushButton *m_haltButton = nullptr;
    QPushButton *m_resumeButton = nullptr;
    QPushButton *m_stepButton = nullptr;
    QPushButton *m_resetButton = nullptr;
    QPushButton *m_refreshRegistersButton = nullptr;

    QTableWidget *m_registerTable = nullptr;

    QLineEdit *m_memoryAddressEdit = nullptr;
    QSpinBox *m_memoryLengthSpin = nullptr;
    QPushButton *m_readMemoryButton = nullptr;
    QPlainTextEdit *m_memoryDisplay = nullptr;
    QLineEdit *m_memoryWriteEdit = nullptr;
    QPushButton *m_writeMemoryButton = nullptr;

    QLineEdit *m_breakpointAddressEdit = nullptr;
    QComboBox *m_breakpointTypeCombo = nullptr;
    QPushButton *m_addBreakpointButton = nullptr;
    QPushButton *m_removeBreakpointButton = nullptr;
    QTableWidget *m_breakpointTable = nullptr;

    QLineEdit *m_elfPathEdit = nullptr;
    QLineEdit *m_addr2linePathEdit = nullptr;
    QPushButton *m_loadElfButton = nullptr;
    QPushButton *m_clearElfButton = nullptr;
    QLabel *m_symbolStatusLabel = nullptr;
    QLineEdit *m_symbolSearchEdit = nullptr;
    QPushButton *m_symbolSearchButton = nullptr;
    QPushButton *m_symbolBreakpointButton = nullptr;
    QTableWidget *m_symbolTable = nullptr;
    QLabel *m_pcLabel = nullptr;
    quint64 m_symbolRevision = 0;

    QLineEdit *m_monitorCommandEdit = nullptr;
    QPushButton *m_monitorSendButton = nullptr;
    QPlainTextEdit *m_log = nullptr;

    QLabel *m_errorLabel = nullptr;
    QLabel *m_noticeLabel = nullptr;
    QTimer *m_noticeTimer = nullptr;
};

} // namespace egt::debug
