#pragma once

#include "tools/qlog/application/QlogApi.h"
#include "tools/qlog/application/QlogTypes.h"

#include <QVector>
#include <QWidget>

#include <functional>
#include <memory>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTableWidget;
class QTimer;
/// core/Settings.h defines this type in the global namespace.
class Settings;

namespace egt::qlog {

/// File dialogs are injected so tests (and the offscreen smoke run) never open
/// a native dialog.
struct QlogPickers {
    std::function<QString(QWidget *parent, const QString &caption, const QString &filter)> open;
    std::function<QString(QWidget *parent, const QString &suggestedName)> saveJson;
};

/// The QuickLog pane: dictionary inputs, stream input, protocol config,
/// filters, decoded table, stats and an activity log.
///
/// Everything that touches data goes through the injected QlogApi; this widget
/// reads no file, parses no frame and never touches infrastructure. The
/// snapshot carries the rows of the current filter (at most kMaxRows), so the
/// pane only formats them. Every slot contains its own exceptions: an
/// exception escaping a Qt slot ends the process.
class QlogPane : public QWidget {
    Q_OBJECT
public:
    explicit QlogPane(QlogApi *api, QWidget *parent = nullptr, QlogPickers pickers = {},
                      std::shared_ptr<Settings> settings = {});

    void applySnapshot(const QlogSnapshotPtr &snapshot);
    void applyProgress(const QlogSnapshotPtr &snapshot);
    void showOverflow(int dropped);

    ProtocolConfig protocolConfig() const;
    QlogFilter filterFromBar() const;

    QlogSnapshotPtr snapshot() const { return m_snapshot; }
    const QVector<QlogRow> &shownRows() const { return m_shownRows; }
    QString messageText() const;
    QString logText() const;

    QLineEdit *elfEdit() const { return m_elfEdit; }
    QLineEdit *dictionaryJsonEdit() const { return m_jsonEdit; }
    QLineEdit *streamEdit() const { return m_streamEdit; }
    QPushButton *openButton() const { return m_openButton; }
    QPushButton *exportDictionaryButton() const { return m_exportDictionaryButton; }
    QCheckBox *timestampBox() const { return m_timestampBox; }
    QComboBox *tsBytesCombo() const { return m_tsBytesCombo; }
    QComboBox *longBytesCombo() const { return m_longBytesCombo; }
    QComboBox *ptrBytesCombo() const { return m_ptrBytesCombo; }
    QCheckBox *severityBox(int severity) const;
    QLineEdit *searchEdit() const { return m_searchEdit; }
    QPushButton *clearFilterButton() const { return m_clearFilterButton; }
    QLabel *statsLabel() const { return m_statsLabel; }
    QTableWidget *table() const { return m_table; }
    QPlainTextEdit *logView() const { return m_logView; }

private slots:
    void onOpenClicked();
    void onBrowseElf();
    void onBrowseDictionaryJson();
    void onBrowseStream();
    void onExportDictionary();
    void onFilterChanged();
    void onSearchChanged(const QString &text);
    void onSearchTimeout();
    void onClearFilterClicked();

private:
    void buildUi();
    void applySettings();
    void persistPaths();
    void syncStats(const QlogSnapshot &snapshot);
    void syncTable(const QlogSnapshot &snapshot);
    void syncMessage(const QlogSnapshot &snapshot);
    void showMessage(const QString &text, const QString &color);
    void appendLog(const QString &text);
    void browseInto(QLineEdit *edit, const QString &caption, const QString &filter);

    QlogApi *m_api = nullptr;
    QlogPickers m_pickers;
    std::shared_ptr<Settings> m_settings;
    QlogSnapshotPtr m_snapshot;
    QVector<QlogRow> m_shownRows;
    QString m_lastNotice;

    QLineEdit *m_elfEdit = nullptr;
    QLineEdit *m_jsonEdit = nullptr;
    QLineEdit *m_streamEdit = nullptr;
    QPushButton *m_browseElfButton = nullptr;
    QPushButton *m_browseJsonButton = nullptr;
    QPushButton *m_browseStreamButton = nullptr;
    QPushButton *m_openButton = nullptr;
    QPushButton *m_exportDictionaryButton = nullptr;
    QCheckBox *m_timestampBox = nullptr;
    QComboBox *m_tsBytesCombo = nullptr;
    QComboBox *m_longBytesCombo = nullptr;
    QComboBox *m_ptrBytesCombo = nullptr;
    QVector<QCheckBox *> m_severityBoxes;
    QLineEdit *m_searchEdit = nullptr;
    QPushButton *m_clearFilterButton = nullptr;
    QLabel *m_statsLabel = nullptr;
    QLabel *m_messageLabel = nullptr;
    QTableWidget *m_table = nullptr;
    QPlainTextEdit *m_logView = nullptr;
    QTimer *m_searchTimer = nullptr;
};

} // namespace egt::qlog
