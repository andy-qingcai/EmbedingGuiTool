#pragma once

#include "tools/hci/application/HciApi.h"

#include <QHash>
#include <QWidget>

#include <functional>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTableWidget;
class QTimer;

namespace egt::hci {

using HciFilePicker = std::function<QString(QWidget *)>;

QString formatTimeUs(qint64 unixUs);
QString formatDatetimeUs(qint64 unixUs);
QString formatHexBlock(const QString &text, int perLine = 16);
QString describeDetail(const HciDetail &detail);

/// The HCI-log pane: source bar, counters, filter bar, table, details.
///
/// Everything that touches data goes through the injected HciApi; this widget
/// parses no file and never touches infrastructure. snapshot() carries the rows
/// of the current filter (at most kMaxRows), so the pane only formats them; the
/// selected row's fields come from api->record(index). Failures are shown
/// verbatim in an inline notice label, and every slot contains its own
/// exceptions (an exception escaping a Qt slot ends the process).
class HciPane : public QWidget {
    Q_OBJECT
public:
    explicit HciPane(HciApi *api, QWidget *parent = nullptr, int maxRows = kMaxRows,
                     HciFilePicker filePicker = {});

    void applySnapshot(const HciSnapshotPtr &snapshot);
    void applyProgress(const HciSnapshotPtr &snapshot);
    void showOverflow(int dropped);

    HciFilter filterFromBar() const;

    HciSnapshotPtr snapshot() const { return m_snapshot; }
    const QVector<HciRow> &shownRows() const { return m_shownRows; }
    QString messageText() const;
    QString detailText() const;
    /// Write the currently shown rows as UTF-8-BOM CSV. Returns false + error.
    bool exportCsv(const QString &path, QString *error) const;

    QPushButton *openButton() const { return m_openButton; }
    QLabel *sourceLabel() const { return m_sourceLabel; }
    QLabel *formatLabel() const { return m_formatLabel; }
    QLabel *statsLabel() const { return m_statsLabel; }
    QLabel *timeLabel() const { return m_timeLabel; }
    QTableWidget *table() const { return m_table; }
    QPlainTextEdit *detailView() const { return m_detailView; }
    QComboBox *directionCombo() const { return m_directionCombo; }
    QLineEdit *searchEdit() const { return m_searchEdit; }
    QPushButton *clearFilterButton() const { return m_clearFilterButton; }
    QPushButton *openFolderButton() const { return m_openFolderButton; }
    QPushButton *exportButton() const { return m_exportButton; }
    QComboBox *searchModeCombo() const { return m_searchModeCombo; }
    QCheckBox *kindBox(const QString &kind) const { return m_kindBoxes.value(kind); }

private slots:
    void onOpenClicked();
    void onFilterChanged();
    void onSearchChanged(const QString &text);
    void onSearchTimeout();
    void onClearFilterClicked();
    void onSelectionChanged();
    void onOpenFolderClicked();
    void onExportClicked();
    void onRowDoubleClicked(int row, int column);

private:
    void buildUi();
    void syncSource(const HciSnapshot &snapshot);
    void syncStats(const HciSnapshot &snapshot);
    void syncTable(const HciSnapshot &snapshot);
    void syncMessage(const HciSnapshot &snapshot);
    void showMessage(const QString &text, const QString &color);
    void showSelected();
    void showDetailDialog(const HciDetail &detail);

    HciApi *m_api = nullptr;
    int m_maxRows = kMaxRows;
    HciFilePicker m_filePicker;
    HciSnapshotPtr m_snapshot;
    QVector<HciRow> m_shownRows;
    bool m_updatingTable = false;

    QPushButton *m_openButton = nullptr;
    QPushButton *m_openFolderButton = nullptr;
    QPushButton *m_exportButton = nullptr;
    QLabel *m_sourceLabel = nullptr;
    QLabel *m_formatLabel = nullptr;
    QLabel *m_statsLabel = nullptr;
    QLabel *m_timeLabel = nullptr;
    QLabel *m_messageLabel = nullptr;
    QHash<QString, QCheckBox *> m_kindBoxes;
    QComboBox *m_directionCombo = nullptr;
    QLineEdit *m_searchEdit = nullptr;
    QComboBox *m_searchModeCombo = nullptr;
    QPushButton *m_clearFilterButton = nullptr;
    QTableWidget *m_table = nullptr;
    QPlainTextEdit *m_detailView = nullptr;
    QTimer *m_searchTimer = nullptr;
};

} // namespace egt::hci
