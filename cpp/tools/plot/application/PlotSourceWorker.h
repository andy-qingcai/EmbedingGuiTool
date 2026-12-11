#pragma once

#include "core/RawSource.h"
#include "tools/plot/domain/ParserSpec.h"
#include "tools/plot/domain/Sample.h"

#include <QByteArray>
#include <QHash>
#include <QMap>
#include <QMutex>
#include <QObject>
#include <QQueue>
#include <QString>

#include <atomic>

class QTimer;

namespace egt::plot {

/// Listener + parser for one source session. Raw chunks are enqueued on the
/// producer thread and parsed on the plot worker thread; only bounded batches
/// cross to the GUI. It never reads a port or creates a widget.
class PlotSourceWorker : public QObject, public egt::IRawSourceListener {
    Q_OBJECT
public:
    PlotSourceWorker(egt::IRawSource *source, QString sessionId, QObject *parent = nullptr);
    ~PlotSourceWorker() override;

    void attach();
    void detach();

public slots:
    void start();
    void stop();
    void setSpec(const egt::plot::ParserSpec &spec);
    /// Analysis pause: drop incoming chunks (counting them) and clear the
    /// partial line, so resuming starts fresh with a gap. The source and its
    /// capture keep running.
    void setPaused(bool paused);
    void drain();

signals:
    void batchReady(const QList<egt::plot::SeriesBatch> &batches);
    void sourceStatus(quint64 chunks, quint64 points, quint64 droppedBytes, int queuedBytes);

private:
    void onRawChunk(const egt::RawChunk &chunk) override;
    void onSourceSessions(const QList<egt::SourceSessionInfo> &) override {}

    egt::IRawSource *m_source = nullptr;
    QString m_sessionId;
    QMutex m_mutex;
    QQueue<egt::RawChunk> m_queue;
    int m_queuedBytes = 0;
    quint64 m_droppedBytes = 0;
    quint64 m_chunks = 0;
    quint64 m_points = 0;
    QByteArray m_textBuffer;
    ParserSpec m_spec;
    QMap<QString, int> m_seriesByName;
    QHash<int, QString> m_seriesNames;
    int m_nextSeries = 0;
    double m_rowIndex = 0;
    QTimer *m_timer = nullptr;
    bool m_attached = false;
    std::atomic<bool> m_gapPending{false};
    std::atomic<bool> m_paused{false};
};

} // namespace egt::plot
