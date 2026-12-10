#pragma once

#include <QByteArray>
#include <QFile>
#include <QObject>
#include <QSerialPort>
#include <QString>
#include <QTimer>

class RingBuffer;

/// Owns the port (or the synthetic performance source) and the capture file.
/// It lives on a dedicated QThread; the GUI only touches the ring and counters.
class SerialWorker : public QObject {
    Q_OBJECT
public:
    SerialWorker(RingBuffer *ring, QObject *parent = nullptr);
    ~SerialWorker() override;

public slots:
    void start(const QString &portName, int baudRate, bool capture, const QString &workspace);
    void stop();
    void write(const QByteArray &data);

signals:
    void opened(bool ok, const QString &message);
    void closed();
    void failure(const QString &message);
    void stats(quint64 rxBytes, quint64 txBytes, quint64 droppedBytes, int rateBytesPerSec);

private slots:
    void onReadyRead();
    void onSerialError(QSerialPort::SerialPortError error);
    void onSimTick();
    void publishStats();

private:
    void appendIncoming(const QByteArray &data);
    bool openCapture(const QString &workspace, const QString &portName);
    void closeCapture();

    RingBuffer *m_ring = nullptr;
    QSerialPort *m_port = nullptr;
    QTimer *m_simTimer = nullptr;
    QTimer *m_statsTimer = nullptr;
    QFile m_capture;
    QString m_portName;
    quint64 m_rx = 0;
    quint64 m_tx = 0;
    quint64 m_lastRxAtStats = 0;
    qint64 m_lastStatsMs = 0;
    QByteArray m_simBlock;
    quint64 m_simSeq = 0;
    bool m_capturing = false;
};
