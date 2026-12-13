#pragma once

#include "tools/tsprof/application/dtos.h"

#include <QWidget>

#include <functional>

class QLabel;
class QPushButton;
class QTableWidget;
class QTabWidget;
class Settings;

namespace egt::tsprof {

class ITsprofApi;

/// Adaptive tick duration: "1.234567 s", "12.345 ms", "123.456 µs", "123 ns".
QString formatTicks(quint64 ticks, quint32 tickHz);

/// Thousands-separated integer ("1,234,567").
QString formatCount(quint64 value);

/// The timestamp-trace pane: file bar, session summary, and four tabs.
///
/// Everything data-related goes through the injected ITsprofApi; this widget
/// never opens, reads or decodes a file itself and holds no domain state beyond
/// the snapshot it was handed. The tabs answer the four questions of a
/// timestamp trace:
///
/// * 概览 - one row per channel plus the drop/gap accounting;
/// * 区间 - every LIFO-paired BEGIN/END span, with gap-crossing marked;
/// * 异常 - unmatched END, unclosed BEGIN, reserved types, corrupted spans,
///   SEQ gaps and truncation, each with its concrete detail;
/// * 统计 - count/total/min/max/mean/p50/p95/p99 per channel.
///
/// The file dialog is the only I/O trigger. Constructing the pane touches no
/// file, opens no port and writes no settings.
class TsprofPane final : public QWidget {
    Q_OBJECT
public:
    /// Returns the chosen path, or an empty string when the user cancelled.
    using FilePicker = std::function<QString(QWidget *)>;
    /// Returns the chosen export path, or an empty string when cancelled.
    using ExportPicker = std::function<QString(QWidget *, const QString &suggestedName)>;

    static constexpr int kSpanRowLimit = 5000;
    static constexpr int kAnomalyRowLimit = 2000;
    static constexpr int kGapRowLimit = 2000;

    explicit TsprofPane(ITsprofApi &api, Settings *settings = nullptr,
                        QWidget *parent = nullptr);
    TsprofPane(ITsprofApi &api, Settings *settings, FilePicker filePicker,
               ExportPicker csvPicker, ExportPicker jsonPicker, QWidget *parent = nullptr);
    ~TsprofPane() override;

public slots:
    /// Take one published snapshot (called on the GUI thread by the bridge).
    void applySnapshot(const egt::tsprof::TsprofSnapshot &snapshot);
    /// The GUI fell behind; say so instead of pretending every state was shown.
    void onSnapshotsDropped(int count);

public:
    const TsprofSnapshot &snapshot() const { return m_snapshot; }

    /// Write the span table as UTF-8 CSV with a BOM. Returns false + error.
    bool exportCsv(const QString &path, QString *error = nullptr) const;
    /// Write the full JSON report (span list capped). Returns false + error.
    bool exportJson(const QString &path, QString *error = nullptr) const;

    QPushButton *openButton() const { return m_openButton; }
    QPushButton *exportCsvButton() const { return m_exportCsvButton; }
    QPushButton *exportJsonButton() const { return m_exportJsonButton; }
    QLabel *sourceLabel() const { return m_sourceLabel; }
    QLabel *sessionLabel() const { return m_sessionLabel; }
    QLabel *accountLabel() const { return m_accountLabel; }
    QLabel *errorLabel() const { return m_errorLabel; }
    QLabel *noticeLabel() const { return m_noticeLabel; }
    QTabWidget *tabs() const { return m_tabs; }
    QTableWidget *channelTable() const { return m_channelTable; }
    QTableWidget *gapTable() const { return m_gapTable; }
    QTableWidget *spanTable() const { return m_spanTable; }
    QTableWidget *anomalyTable() const { return m_anomalyTable; }
    QTableWidget *statsTable() const { return m_statsTable; }

private slots:
    void onOpen();
    void onExportCsv();
    void onExportJson();

private:
    void buildUi();
    void renderSnapshot();
    void renderSource();
    void renderSummary(const Analysis &analysis);
    void renderChannels(const Analysis &analysis);
    void renderGaps(const Analysis &analysis);
    void renderSpans(const Analysis &analysis);
    void renderAnomalies(const Analysis &analysis);
    void renderStats(const Analysis &analysis);
    void updateActions();

    void showError(const QString &message);
    void showNotice(const QString &message);
    void persistLastPath(const QString &path);
    void persistLastExportDir(const QString &path);
    QString suggestedName(const QString &suffix) const;
    QString lastPath() const;
    QString lastExportDir() const;

    ITsprofApi &m_api;
    Settings *m_settings = nullptr;
    FilePicker m_filePicker;
    ExportPicker m_csvPicker;
    ExportPicker m_jsonPicker;
    TsprofSnapshot m_snapshot;

    QPushButton *m_openButton = nullptr;
    QPushButton *m_exportCsvButton = nullptr;
    QPushButton *m_exportJsonButton = nullptr;
    QLabel *m_sourceLabel = nullptr;
    QLabel *m_sessionLabel = nullptr;
    QLabel *m_accountLabel = nullptr;
    QLabel *m_errorLabel = nullptr;
    QLabel *m_noticeLabel = nullptr;
    QTabWidget *m_tabs = nullptr;
    QTableWidget *m_channelTable = nullptr;
    QLabel *m_gapLabel = nullptr;
    QTableWidget *m_gapTable = nullptr;
    QLabel *m_gapNoteLabel = nullptr;
    QLabel *m_spanLabel = nullptr;
    QTableWidget *m_spanTable = nullptr;
    QLabel *m_spanNoteLabel = nullptr;
    QLabel *m_anomalyLabel = nullptr;
    QTableWidget *m_anomalyTable = nullptr;
    QLabel *m_anomalyNoteLabel = nullptr;
    QLabel *m_statsLabel = nullptr;
    QTableWidget *m_statsTable = nullptr;
};

} // namespace egt::tsprof
