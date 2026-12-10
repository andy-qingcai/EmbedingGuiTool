#pragma once

#include "core/RawSource.h"
#include "tools/heatmap/domain/FrameData.h"
#include "tools/heatmap/domain/MatrixFrameDecoder.h"

#include <QByteArray>
#include <QMutex>
#include <QObject>
#include <QQueue>
#include <QString>

class QTimer;

namespace egt::heatmap {

/// Listens to one raw source session and decodes fixed binary frames on its own
/// worker thread. Only decoded frames and counters reach the GUI.
class HeatmapSourceWorker : public QObject, public egt::IRawSourceListener {
    Q_OBJECT
public:
    HeatmapSourceWorker(egt::IRawSource *source, QString sessionId, QObject *parent = nullptr);
    ~HeatmapSourceWorker() override;

    void attach();
    void detach();

public slots:
    void start();
    void stop();
    void setSpec(const egt::heatmap::FrameSpec &spec);
    void drain();

signals:
    void frameReady(const egt::heatmap::FrameData &frame);
    void sourceStatus(quint64 frames, quint64 skippedBytes, quint64 badFrames, int queuedBytes);

private:
    void onRawChunk(const egt::RawChunk &chunk) override;
    void onSourceSessions(const QList<egt::SourceSessionInfo> &) override {}

    egt::IRawSource *m_source = nullptr;
    QString m_sessionId;
    QMutex m_mutex;
    QQueue<egt::RawChunk> m_queue;
    int m_queuedBytes = 0;
    quint64 m_droppedBytes = 0;
    quint64 m_frames = 0;
    MatrixFrameDecoder m_decoder;
    QTimer *m_timer = nullptr;
    bool m_attached = false;
};

} // namespace egt::heatmap
