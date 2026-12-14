#pragma once

#include "tools/modbus/application/dtos.h"
#include "tools/modbus/application/facade.h"

#include <QWidget>

class Settings;

class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTableWidget;

namespace egt::modbus {

/// The Modbus master console pane.
///
/// Every request goes through the injected ModbusApi. The pane composes a
/// connection configuration or request from its fields only after a button
/// click; constructing it opens nothing, and activation of the tool never
/// touches TCP or a serial port. Settings under `modbus/` are read in the
/// constructor and written only from user actions.
class ModbusPane final : public QWidget {
    Q_OBJECT
public:
    static constexpr int LogBlockLimit = 2000;
    static constexpr int ResponseRowLimit = 512;

    explicit ModbusPane(ModbusApi *api, Settings *settings = nullptr,
                        QWidget *parent = nullptr);
    ~ModbusPane() override = default;

    /// The connection configuration currently shown in the fields.
    ModbusConnectionConfig configFromFields() const;
    /// The request currently shown in the fields; throws ModbusValidationError.
    ModbusRequest requestFromFields() const;

    ModbusSnapshot snapshot() const { return m_snapshot; }

    void detachApi();
    void detachSettings();

    // Widgets exposed for tests and the module; the pane owns them.
    QComboBox *modeCombo() const { return m_modeCombo; }
    QLineEdit *hostEdit() const { return m_hostEdit; }
    QSpinBox *portSpin() const { return m_portSpin; }
    QComboBox *sessionCombo() const { return m_sessionCombo; }
    QPushButton *refreshSessionsButton() const { return m_refreshSessionsButton; }
    QLineEdit *endpointEdit() const { return m_endpointEdit; }
    QSpinBox *baudSpin() const { return m_baudSpin; }
    QSpinBox *timeoutSpin() const { return m_timeoutSpin; }
    QPushButton *connectButton() const { return m_connectButton; }
    QPushButton *disconnectButton() const { return m_disconnectButton; }
    QLabel *badge() const { return m_badge; }
    QLabel *statusLabel() const { return m_statusLabel; }
    QLabel *errorLabel() const { return m_errorLabel; }
    QLabel *hintLabel() const { return m_hintLabel; }
    QComboBox *functionCombo() const { return m_functionCombo; }
    QSpinBox *unitSpin() const { return m_unitSpin; }
    QSpinBox *addressSpin() const { return m_addressSpin; }
    QSpinBox *quantitySpin() const { return m_quantitySpin; }
    QComboBox *coilValueCombo() const { return m_coilValueCombo; }
    QSpinBox *registerValueSpin() const { return m_registerValueSpin; }
    QLineEdit *valuesEdit() const { return m_valuesEdit; }
    QPushButton *sendButton() const { return m_sendButton; }
    QLabel *writeHintLabel() const { return m_writeHint; }
    QPlainTextEdit *responseHexEdit() const { return m_responseHex; }
    QTableWidget *responseTable() const { return m_responseTable; }
    QPlainTextEdit *logView() const { return m_logView; }
    QPushButton *clearLogButton() const { return m_clearLogButton; }

    bool rtuRowVisible() const;
    bool tcpRowVisible() const;
    bool coilValueRowVisible() const;
    bool registerValueRowVisible() const;
    bool multiValueRowVisible() const;

public slots:
    void applySnapshot(const egt::modbus::ModbusSnapshot &snapshot);
    void applyLog(const egt::modbus::ModbusLogEvent &event);
    void showOverflow(int dropped);
    void clearLog();

private slots:
    void onModeChanged();
    void onFunctionChanged();
    void onConnect();
    void onDisconnect();
    void onSend();
    void onRefreshSessions();
    void onClearLog();

private:
    void buildUi();
    void loadSettings();
    void persistSettings();
    void refreshSessionCombo(const QString &preferred = QString());
    void updateModeRows();
    void updateFunctionRows();
    void refreshControls();
    void renderResponse();
    void appendLogLine(const ModbusLogEvent &event);
    void showError(const QString &message);
    void clearLocalError();
    FunctionCode currentFunction() const;
    int functionIndex(int functionByte) const;

    ModbusApi *m_api = nullptr;
    Settings *m_settings = nullptr;
    ModbusSnapshot m_snapshot;
    QString m_localError;

    QComboBox *m_modeCombo = nullptr;
    QWidget *m_tcpRow = nullptr;
    QWidget *m_rtuRow = nullptr;
    QLineEdit *m_hostEdit = nullptr;
    QSpinBox *m_portSpin = nullptr;
    QComboBox *m_sessionCombo = nullptr;
    QPushButton *m_refreshSessionsButton = nullptr;
    QLineEdit *m_endpointEdit = nullptr;
    QSpinBox *m_baudSpin = nullptr;
    QSpinBox *m_timeoutSpin = nullptr;
    QPushButton *m_connectButton = nullptr;
    QPushButton *m_disconnectButton = nullptr;
    QLabel *m_badge = nullptr;
    QLabel *m_errorLabel = nullptr;
    QLabel *m_hintLabel = nullptr;

    QComboBox *m_functionCombo = nullptr;
    QSpinBox *m_unitSpin = nullptr;
    QSpinBox *m_addressSpin = nullptr;
    QSpinBox *m_quantitySpin = nullptr;
    QWidget *m_coilValueRow = nullptr;
    QComboBox *m_coilValueCombo = nullptr;
    QWidget *m_registerValueRow = nullptr;
    QSpinBox *m_registerValueSpin = nullptr;
    QWidget *m_multiValueRow = nullptr;
    QLineEdit *m_valuesEdit = nullptr;
    QPushButton *m_sendButton = nullptr;
    QLabel *m_writeHint = nullptr;

    QPlainTextEdit *m_responseHex = nullptr;
    QTableWidget *m_responseTable = nullptr;
    QPlainTextEdit *m_logView = nullptr;
    QPushButton *m_clearLogButton = nullptr;
    QLabel *m_statusLabel = nullptr;
};

} // namespace egt::modbus
