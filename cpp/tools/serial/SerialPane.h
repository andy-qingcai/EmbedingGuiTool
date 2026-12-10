#pragma once

#include <QWidget>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTimer;
class SerialSession;

class SerialPane : public QWidget {
    Q_OBJECT
public:
    explicit SerialPane(const QString &workspace, QWidget *parent = nullptr);
    ~SerialPane() override;
    void startDemo();

private slots:
    void refreshPorts();
    void openPort();
    void closePort();
    void sendLine();
    void drain();
    void onOpened(bool ok, const QString &message);
    void onStats(quint64 rx, quint64 tx, quint64 dropped, int rate);

private:
    void appendText(const QByteArray &data);

    QString m_workspace;
    SerialSession *m_session = nullptr;
    QComboBox *m_portCombo = nullptr;
    QComboBox *m_baudCombo = nullptr;
    QComboBox *m_modeCombo = nullptr;
    QCheckBox *m_captureCheck = nullptr;
    QPushButton *m_openButton = nullptr;
    QPushButton *m_closeButton = nullptr;
    QPushButton *m_sendButton = nullptr;
    QLineEdit *m_sendEdit = nullptr;
    QPlainTextEdit *m_view = nullptr;
    QLabel *m_status = nullptr;
    QLabel *m_rate = nullptr;
    QTimer *m_drainTimer = nullptr;
    quint64 m_lastDropped = 0;
    int m_frames = 0;
};
