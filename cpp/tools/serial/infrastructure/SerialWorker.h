#pragma once

#include "core/RawSource.h"
#include "tools/serial/domain/Framing.h"
#include "tools/serial/domain/SerialConfig.h"
#include "tools/serial/domain/Stream.h"

#include <QByteArray>
#include <QFile>
#include <QObject>
#include <QSerialPort>
#include <QString>
#include <QTimer>

#include <memory>

class QStringDecoder;

namespace egt::serial {

/// Owns one endpoint, its framer, capture files and counters. Lives on a
/// dedicated QThread; the GUI and the service only receive signals.
class SerialWorker : public QObject {
    Q_OBJECT
public:
    explicit SerialWorker(const QString &sessionId, QObject *parent = nullptr);
    ~SerialWorker() override;

public slots:
    void start(const egt::serial::SerialConfig &config, bool capture, const QString &workspace);
    void stop();
    void write(const QByteArray &payload);
    void setFraming(egt::serial::FramingMode mode);
    void setCapture(bool enabled);

signals:
    void opened(bool ok, const QString &message);
    void capturePathChanged(const QString &path);
    void closed();
    void failure(const QString &message);
    void rawChunk(const egt::RawChunk &chunk);
    void recordsReady(const QList<egt::serial::StreamRecord> &records);
    void stats(quint64 rxBytes, quint64 txBytes, quint64 droppedRecords, int rateBytesPerSec);

private slots:
    void onReadyRead();
    void onSerialError(QSerialPort::SerialPortError error);
    void onSimTick();
    void flushRecords();
    void publishStats();

private:
    bool openCapture(const QString &workspace);
    void closeCapture();
    void writeBinlogRecord(egt::serial::Direction direction, const QByteArray &payload);
    void writeLogLine(egt::serial::Direction direction, const QString &text);
    void appendIncoming(const QByteArray &bytes, qint64 timestampNs);
    void appendRecord(const FramedRecord &framed);
    void appendNotice(const QString &text);
    void appendTx(const QByteArray &bytes);
    QString decode(const QByteArray &bytes);
    void startVirtual(const SerialConfig &config);
    QByteArray makePerfChunk();
    QByteArray makeSensorLine();
    QByteArray makeBinaryFrame();
    QByteArray makeMatrixFrame();

    QString m_sessionId;
    QString m_workspace;
    SerialConfig m_config;
    FramingMode m_framing = FramingMode::Chunk;
    std::unique_ptr<Framer> m_framer;
    std::unique_ptr<QStringDecoder> m_decoder;

    QSerialPort *m_port = nullptr;
    QTimer *m_simTimer = nullptr;
    QTimer *m_statsTimer = nullptr;
    QTimer *m_flushTimer = nullptr;

    QFile m_binFile;
    QFile m_logFile;
    QString m_captureDir;
    QString m_capturePath;
    bool m_capturing = false;

    QList<StreamRecord> m_pendingRecords;
    int m_pendingBytes = 0;
    quint64 m_seq = 0;
    quint64 m_chunkSeq = 0;
    quint64 m_rx = 0;
    quint64 m_tx = 0;
    quint64 m_droppedRecords = 0;
    quint64 m_lastRxAtStats = 0;
    qint64 m_lastStatsMs = 0;
    quint64 m_simCounter = 0;
    QString m_virtualKind;
    bool m_running = false;
    bool m_stopping = false;
    bool m_closedEmitted = false;
    /// True while `start()` is inside `QSerialPort::open()`: the port emits
    /// `errorOccurred` synchronously and `onSerialError` must not stop (and
    /// delete) the port before `start()` has reported the failure.
    bool m_opening = false;
};

} // namespace egt::serial
