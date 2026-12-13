#pragma once

#include "tools/blebridge/application/BleBridgeApi.h"

#include <QVector>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTabWidget;
class QTableWidget;

class Settings;

namespace egt::blebridge {

/// Chinese label of an HCI address type (0 public, 1 random).
QString addressTypeText(quint8 addrType);
/// Chinese label of the HCI LE advertisement event type carried by EVT.SCAN.
QString advTypeText(quint8 advType);
/// "0xFFE0 0x180F …" for a device row.
QString serviceUuidText(const QVector<quint16> &uuids);

/// The BLE-bridge pane: session bar, scan table, connect/GATT forms and logs.
///
/// Everything that touches data goes through the injected BleBridgeApi; this
/// widget parses nothing from the wire and never touches infrastructure. Every
/// hardware action (attach, open, scan, connect, write, reset) is a button.
/// Settings are only read in the constructor and written from user actions.
class BleBridgePane : public QWidget {
public:
    explicit BleBridgePane(BleBridgeApi *api, Settings *settings, QWidget *parent = nullptr);

    void applySnapshot(const BleBridgeSnapshotPtr &snapshot);
    void showOverflow(int dropped);

    BleBridgeSnapshotPtr snapshot() const { return m_snapshot; }
    QString messageText() const;

    QComboBox *sessionCombo() const { return m_sessionCombo; }
    QPushButton *refreshButton() const { return m_refreshButton; }
    QPushButton *attachButton() const { return m_attachButton; }
    QPushButton *detachButton() const { return m_detachButton; }
    QPushButton *openButton() const { return m_openButton; }
    QPushButton *closeOwnedButton() const { return m_closeOwnedButton; }
    QPushButton *pingButton() const { return m_pingButton; }
    QPushButton *infoButton() const { return m_infoButton; }
    QPushButton *scanStartButton() const { return m_scanStartButton; }
    QPushButton *scanStopButton() const { return m_scanStopButton; }
    QSpinBox *scanDurationSpin() const { return m_scanDurationSpin; }
    QTableWidget *deviceTable() const { return m_deviceTable; }
    QLineEdit *addressEdit() const { return m_addressEdit; }
    QCheckBox *randomAddressCheck() const { return m_randomCheck; }
    QLineEdit *nameEdit() const { return m_nameEdit; }
    QLineEdit *uuidEdit() const { return m_uuidEdit; }
    QLineEdit *valueEdit() const { return m_valueEdit; }
    QTableWidget *notificationTable() const { return m_notificationTable; }
    QTableWidget *eventTable() const { return m_eventTable; }
    QPlainTextEdit *infoView() const { return m_infoView; }
    QLabel *linkLabel() const { return m_linkLabel; }
    QLabel *connectionLabel() const { return m_connectionLabel; }
    QLabel *countersLabel() const { return m_countersLabel; }
    QLabel *errorLabel() const { return m_errorLabel; }

private:
    void buildUi();
    void refreshSessions(const QString &preferredSessionId = {});
    void applySnapshotToWidgets(const BleBridgeSnapshot &snapshot);
    void updateEnabledState(const BleBridgeSnapshot &snapshot);
    void syncDeviceTable(const QVector<ScanDevice> &devices);
    void syncEventTable(const QVector<BridgeEventRow> &rows);
    void syncNotificationTable(const QVector<NotificationRow> &rows);
    void showMessage(const QString &text, bool error);
    bool parseUuidField(QLineEdit *edit, const QString &fieldName, quint16 *uuid);
    QString currentSessionId() const;
    QString currentSessionEndpoint() const;
    void rememberSession(const QString &sessionId, const QString &endpoint);
    void fillAddressFromDevice(int row);

    void doAttach();
    void doDetach();
    void doOpenSession();
    void doCloseOwnedSession();
    void doPing();
    void doInfo();
    void doScanStart();
    void doScanStop();
    void doConnectAddress();
    void doConnectName();
    void doDisconnect();
    void doGattRead();
    void doGattWrite();
    void doSubscribe();
    void doUnsubscribe();
    void doDiscoverServices();
    void doReset();

    BleBridgeApi *m_api = nullptr;
    Settings *m_settings = nullptr;
    BleBridgeSnapshotPtr m_snapshot;
    quint64 m_lastEventIndex = 0;
    quint64 m_lastNotificationIndex = 0;
    QString m_lastInfoText;

    QComboBox *m_sessionCombo = nullptr;
    QPushButton *m_refreshButton = nullptr;
    QPushButton *m_attachButton = nullptr;
    QPushButton *m_detachButton = nullptr;
    QPushButton *m_openButton = nullptr;
    QPushButton *m_closeOwnedButton = nullptr;
    QLabel *m_sourceLabel = nullptr;

    QLabel *m_linkLabel = nullptr;
    QPushButton *m_pingButton = nullptr;
    QPushButton *m_infoButton = nullptr;
    QPushButton *m_resetButton = nullptr;

    QSpinBox *m_scanDurationSpin = nullptr;
    QPushButton *m_scanStartButton = nullptr;
    QPushButton *m_scanStopButton = nullptr;
    QLabel *m_scanLabel = nullptr;
    QTableWidget *m_deviceTable = nullptr;

    QLineEdit *m_addressEdit = nullptr;
    QCheckBox *m_randomCheck = nullptr;
    QPushButton *m_connectButton = nullptr;
    QLineEdit *m_nameEdit = nullptr;
    QPushButton *m_connectNameButton = nullptr;
    QPushButton *m_disconnectButton = nullptr;
    QLabel *m_connectionLabel = nullptr;

    QLineEdit *m_uuidEdit = nullptr;
    QPushButton *m_readButton = nullptr;
    QLineEdit *m_valueEdit = nullptr;
    QCheckBox *m_withResponseCheck = nullptr;
    QPushButton *m_writeButton = nullptr;
    QPushButton *m_subscribeButton = nullptr;
    QPushButton *m_unsubscribeButton = nullptr;
    QLineEdit *m_serviceUuidEdit = nullptr;
    QPushButton *m_discoverButton = nullptr;
    QLabel *m_responseLabel = nullptr;

    QTabWidget *m_tabs = nullptr;
    QTableWidget *m_notificationTable = nullptr;
    QTableWidget *m_eventTable = nullptr;
    QPlainTextEdit *m_infoView = nullptr;

    QLabel *m_countersLabel = nullptr;
    QLabel *m_messageLabel = nullptr;
    QLabel *m_errorLabel = nullptr;
};

} // namespace egt::blebridge
