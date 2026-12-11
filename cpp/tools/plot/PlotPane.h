#pragma once

#include "core/RawSource.h"
#include "platform/StreamPause.h"
#include "tools/plot/application/ParserRegistry.h"
#include "tools/plot/application/PlotBridge.h"
#include "tools/plot/domain/ParserSpec.h"
#include "tools/plot/domain/Sample.h"
#include "tools/plot/domain/SeriesCatalog.h"

#include <QElapsedTimer>
#include <QHash>
#include <QSet>
#include <QWidget>

#include <deque>

namespace egt {
class IRecordHighlighter;
}

class PlotChart;
class QComboBox;
class QLineEdit;
class QPlainTextEdit;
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
class PlotPane : public QWidget, public egt::IStreamPauseListener {
    Q_OBJECT
public:
    explicit PlotPane(egt::IRawSource *serialSource, egt::IRawSource *networkSource,
                      Settings *settings, QWidget *parent = nullptr);
    ~PlotPane() override;
    void startDemo();
    void shutdown();
    /// Optional cross-tool navigation: a hover over a curve reveals the text
    /// record that produced the sample in the serial session window.
    void setRecordHighlighter(egt::IRecordHighlighter *highlighter);
    /// Subscribe to the serial tool's analysis pause. Pausing a session this
    /// pane displays freezes the chart's data and x axis as well.
    void setPauseController(egt::IStreamPauseController *controller);

    // egt::IStreamPauseListener
    void onStreamPaused(const QString &sessionId, bool paused) override;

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
    void openCurveSettings();
    void detachSource();
    void onBatches(const QList<egt::plot::SeriesBatch> &batches);
    void onBatchesReady(const QList<egt::plot::SeriesBatch> &batches, int droppedSinceLast);
    void onChartHovered(int series, double x, double y, bool inside);
    void onFileFinished(bool ok, const QString &message, quint64 lines, quint64 points);

private:
    void startSyntheticDemo();
    void tryAttachDemoSource();
    void detachRuntime(const QString &key);
    void detachAllRuntimes();
    bool hasRuntime(const QString &key) const;
    void onSourceStatusFor(const QString &sessionId, quint64 chunks, quint64 points,
                           quint64 droppedBytes, int queuedBytes);
    void stopFileLoader();
    void applyStoredTransforms();
    void clearTextHighlight();
    egt::plot::ParserSpec editorSpec() const;
    void loadParserForSelection();
    void persistParserEditor(const egt::plot::ParserSpec &spec);

    egt::IRawSource *m_source = nullptr;
    egt::IRawSource *m_networkSource = nullptr;
    Settings *m_settings = nullptr;
    PlotChart *m_chart = nullptr;
    egt::plot::PlotBridge *m_bridge = nullptr;
    quint64 m_bridgeDropped = 0;
    QSpinBox *m_rateSpin = nullptr;
    QSpinBox *m_seriesSpin = nullptr;
    QComboBox *m_refreshCombo = nullptr;
    QPushButton *m_startButton = nullptr;
    QPushButton *m_stopButton = nullptr;
    QComboBox *m_sourceCombo = nullptr;
    QPushButton *m_openSerialButton = nullptr;
    QComboBox *m_parseKindCombo = nullptr;
    QLineEdit *m_delimiterEdit = nullptr;
    QPlainTextEdit *m_patternEdit = nullptr;
    QPushButton *m_parserApplyButton = nullptr;
    QPushButton *m_curveSettingsButton = nullptr;
    QLabel *m_parserStatus = nullptr;
    QString m_pendingAttachKey;
    int m_attachRetries = 0;
    QPushButton *m_attachButton = nullptr;
    QPushButton *m_detachButton = nullptr;
    QPushButton *m_detachAllButton = nullptr;
    QPushButton *m_refreshButton = nullptr;
    QPushButton *m_fileButton = nullptr;
    QLabel *m_status = nullptr;
    QLabel *m_sourceStatus = nullptr;
    QTimer *m_timer = nullptr;
    struct SourceRuntime {
        QString key;
        QString sessionId;
        egt::IRawSource *source = nullptr;
        QThread *thread = nullptr;
        egt::plot::PlotSourceWorker *worker = nullptr;
        /// Opened by this pane (not merely attached): detach closes it.
        bool owned = false;
    };
    QList<SourceRuntime> m_runtimes;
    QSet<QString> m_ownedKeys;
    egt::plot::SeriesCatalog m_catalog;
    QHash<QString, std::deque<egt::plot::TextAnchor>> m_textAnchors;
    egt::IRecordHighlighter *m_highlighter = nullptr;
    egt::IStreamPauseController *m_pauseController = nullptr;
    QSet<QString> m_pausedSessions;
    bool m_analysisPaused = false;
    bool m_followBeforePause = true;
    bool m_shutdownDone = false;
    QString m_highlightedSession;
    qint64 m_lastHighlightNs = 0;
    QElapsedTimer m_highlightClock;
    QThread *m_fileThread = nullptr;
    egt::plot::PlotFileWorker *m_fileWorker = nullptr;
    egt::plot::ParserRegistry m_parserRegistry;
    QElapsedTimer m_clock;
    qint64 m_lastTickMs = 0;
    quint64 m_samplesGenerated = 0;
    qint64 m_paintMs = 0;
    int m_buckets = 0;
    int m_demoRetries = 0;
};
