#pragma once

#include "tools/serial/application/SerialService.h"

#include <QHash>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QSplitter;
class Settings;

namespace egt::serial {

class SerialSessionView;

/// The serial tool page: endpoint configuration plus one visible column per
/// open session. It owns no port and does no I/O; every request goes through
/// the application service, which owns the workers.
class SerialPane : public QWidget {
    Q_OBJECT
public:
    explicit SerialPane(SerialService *service, Settings *settings, const QString &workspace,
                        QWidget *parent = nullptr);
    ~SerialPane() override;

    void startDemo();
    void shutdown();

private slots:
    void refreshPorts();
    void openPort();
    void closeAllSessions();
    void onRecords(const QString &sessionId, const QList<egt::serial::StreamRecord> &records);
    void onSessionChanged(const egt::serial::SessionSnapshot &snapshot);
    void onSessionFailed(const QString &sessionId, const QString &message);

private:
    SerialConfig configFromFields(QString *error) const;
    void openEndpoint(const QString &endpoint, bool capture, bool demo);
    SerialSessionView *ensureView(const SessionSnapshot &snapshot);
    void removeView(const QString &sessionId);

    SerialService *m_service = nullptr;
    Settings *m_settings = nullptr;
    QString m_workspace;
    QComboBox *m_portCombo = nullptr;
    QComboBox *m_baudCombo = nullptr;
    QComboBox *m_dataBitsCombo = nullptr;
    QComboBox *m_parityCombo = nullptr;
    QComboBox *m_stopBitsCombo = nullptr;
    QComboBox *m_flowCombo = nullptr;
    QComboBox *m_encodingCombo = nullptr;
    QCheckBox *m_captureCheck = nullptr;
    QPushButton *m_openButton = nullptr;
    QPushButton *m_refreshButton = nullptr;
    QPushButton *m_closeAllButton = nullptr;
    QLabel *m_status = nullptr;
    QSplitter *m_split = nullptr;
    QHash<QString, SerialSessionView *> m_views;
    QList<QString> m_ownedSessions;
};

} // namespace egt::serial
