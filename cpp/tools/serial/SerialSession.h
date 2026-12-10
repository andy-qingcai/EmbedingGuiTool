#pragma once

#include <QByteArray>
#include <QObject>
#include <QThread>

class RingBuffer;
class SerialWorker;

/// GUI-side handle for one serial session. The worker owns the port; the GUI
/// drains the bounded ring on a timer and never blocks the serial thread.
class SerialSession : public QObject {
    Q_OBJECT
public:
    explicit SerialSession(QObject *parent = nullptr);
    ~SerialSession() override;

    void open(const QString &portName, int baudRate, bool capture, const QString &workspace);
    void close();
    void write(const QByteArray &data);

    QByteArray read(qsizetype maxBytes);
    qsizetype buffered() const;
    quint64 droppedBytes() const;
    bool isOpen() const;

signals:
    void opened(bool ok, const QString &message);
    void closed();
    void failure(const QString &message);
    void stats(quint64 rxBytes, quint64 txBytes, quint64 droppedBytes, int rateBytesPerSec);

private:
    RingBuffer *m_ring = nullptr;
    QThread m_thread;
    SerialWorker *m_worker = nullptr;
    bool m_open = false;
};
