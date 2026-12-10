#pragma once

#include "core/RawSource.h"
#include "tools/plot/domain/ParserSpec.h"
#include "tools/plot/domain/Sample.h"

#include <QElapsedTimer>
#include <QWidget>

class PlotChart;
class QComboBox;
class QLineEdit;
class QLabel;
class QPushButton;
class QSpinBox;
class QThread;
class QTimer;
class Settings;

namespace egt::plot {
class PlotFileWorker;
class PlotSourceWorker;
}

/// Plot demo + live-source page. Synthetic generation and source parsing are
/// separate: the worker parses raw chunks off the GUI thread and only bounded
/// point batches reach the chart.
class PlotPane : public QWidget {
    Q_OBJECT
public:
    explicit PlotPane(egt::IRawSource *source, Settings *settings, QWidget *parent = nullptr);
    ~PlotPane() override;
    void startDemo();
    void shutdown();

private slots:
    void start();
    void stop();
    void clear();
    void tick();
    void benchmark();
    void onPainted(qint64 elapsedMs, int buckets);
    void refreshSources();
    void openFile();
    void openSerialSource();
    void attachSource();
    void tryAttachPending();
    void applyParser();
    void detachSource();
    void onBatches(const QList<egt::plot::SeriesBatch> &batches);
    void onSourceStatus(quint64 chunks, quint64 points, quint64 droppedBytes, int queuedBytes);
    void onFileFinished(bool ok, const QString &message, quint64 lines, quint64 points);

private:
    void startSyntheticDemo();
    void tryAttachDemoSource();
    void detachRuntime();
    void stopFileLoader();

    egt::IRawSource *m_source = nullptr;
    Settings *m_settings = nullptr;
    PlotChart *m_chart = nullptr;
    QSpinBox *m_rateSpin = nullptr;
    QSpinBox *m_seriesSpin = nullptr;
    QComboBox *m_refreshCombo = nullptr;
    QPushButton *m_startButton = nullptr;
    QPushButton *m_stopButton = nullptr;
    QComboBox *m_sourceCombo = nullptr;
    QPushButton *m_openSerialButton = nullptr;
    QComboBox *m_parseKindCombo = nullptr;
    QLineEdit *m_delimiterEdit = nullptr;
    QLineEdit *m_patternEdit = nullptr;
    QPushButton *m_parserApplyButton = nullptr;
    QLabel *m_parserStatus = nullptr;
    QString m_pendingAttachSession;
    int m_attachRetries = 0;
    QPushButton *m_attachButton = nullptr;
    QPushButton *m_detachButton = nullptr;
    QPushButton *m_refreshButton = nullptr;
    QPushButton *m_fileButton = nullptr;
    QLabel *m_status = nullptr;
    QLabel *m_sourceStatus = nullptr;
    QTimer *m_timer = nullptr;
    QThread *m_sourceThread = nullptr;
    egt::plot::PlotSourceWorker *m_sourceWorker = nullptr;
    QThread *m_fileThread = nullptr;
    egt::plot::PlotFileWorker *m_fileWorker = nullptr;
    QString m_attachedSession;
    egt::plot::ParserSpec m_parserSpec;
    QElapsedTimer m_clock;
    qint64 m_lastTickMs = 0;
    quint64 m_samplesGenerated = 0;
    qint64 m_paintMs = 0;
    int m_buckets = 0;
    int m_demoRetries = 0;
};
