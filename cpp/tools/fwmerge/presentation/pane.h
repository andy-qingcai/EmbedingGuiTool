#pragma once

#include "tools/fwmerge/application/dtos.h"
#include "tools/fwmerge/application/facade.h"

#include <QString>
#include <QWidget>

#include <functional>
#include <memory>
#include <optional>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTabWidget;
class QTableWidget;
/// core/Settings.h defines this type in the global namespace.
class Settings;

namespace egt::fwmerge {

/// "0x08000000": eight upper-case hex digits with a 0x prefix.
QString formatAddress(quint32 address);

/// Parse an address typed by the user. Accepts an optional 0x/0X prefix and
/// one to eight hex digits; rejects signs, separators and overflow.
bool parseAddressText(const QString &text, quint32 *address);

/// "01 02 03 …" (at most kPreviewBytes bytes); "—" when empty.
QString hexPreview(const QByteArray &bytes);

/// File dialogs are injected so tests (and the offscreen smoke run) never open
/// a native dialog.
struct FwmergePickers {
    /// `dir` is the remembered last directory, possibly empty.
    std::function<QString(QWidget *parent, const QString &caption, const QString &filter,
                          const QString &dir)>
        open;
    /// `suggestedPath` is a bare file name (or a path when no dir is known).
    std::function<QString(QWidget *parent, const QString &caption,
                          const QString &suggestedPath, const QString &filter,
                          const QString &dir)>
        save;
};

/// The firmware-merge pane: two image slots, merge/compare and export.
///
/// Everything data-related goes through the injected IFwmergeApi; this widget
/// never opens, reads, parses or merges an image itself. Loading is triggered
/// only by the user pressing "加载" (the browse button fills the path and loads
/// it); constructing the pane touches no file, opens no port and writes no
/// settings. Last directories are read when a dialog opens and written after a
/// successful pick under `fwmerge/lastDir` and `fwmerge/lastExportDir`.
///
/// Conflict and diff tables are capped (kConflictRowLimit / kDiffRowLimit rows)
/// and say so instead of pretending every row was shown.
class FwmergePane final : public QWidget {
    Q_OBJECT
public:
    static constexpr int kConflictRowLimit = 2000;
    static constexpr int kDiffRowLimit = 5000;

    explicit FwmergePane(IFwmergeApi &api, QWidget *parent = nullptr);
    FwmergePane(IFwmergeApi &api, FwmergePickers pickers, std::shared_ptr<Settings> settings,
                QWidget *parent = nullptr);
    ~FwmergePane() override;

    bool hasImage(int slot) const;
    bool hasMergedImage() const { return m_merged.has_value(); }
    const std::optional<SparseImage> &mergedImage() const { return m_merged; }
    const std::optional<ImageComparison> &comparison() const { return m_comparison; }

    QLineEdit *pathEdit(int slot) const;
    QComboBox *formatCombo(int slot) const;
    QLineEdit *baseEdit(int slot) const;
    QPushButton *browseButton(int slot) const;
    QPushButton *loadButton(int slot) const;
    QLabel *infoLabel(int slot) const;

    QPushButton *mergeButton() const { return m_mergeButton; }
    QPushButton *compareButton() const { return m_compareButton; }
    QComboBox *policyCombo() const { return m_policyCombo; }
    QComboBox *gapCombo() const { return m_gapCombo; }
    QLineEdit *exportBaseEdit() const { return m_exportBaseEdit; }
    QPushButton *exportHexButton() const { return m_exportHexButton; }
    QPushButton *exportBinButton() const { return m_exportBinButton; }

    QLabel *mergeSummary() const { return m_mergeSummary; }
    QLabel *mergeNote() const { return m_mergeNote; }
    QTableWidget *conflictTable() const { return m_conflictTable; }
    QLabel *diffSummary() const { return m_diffSummary; }
    QLabel *diffNote() const { return m_diffNote; }
    QTableWidget *diffTable() const { return m_diffTable; }
    QLabel *statusLabel() const { return m_statusLabel; }
    QLabel *errorLabel() const { return m_errorLabel; }

private:
    struct SlotWidgets {
        QLineEdit *pathEdit = nullptr;
        QComboBox *formatCombo = nullptr;
        QLineEdit *baseEdit = nullptr;
        QPushButton *browseButton = nullptr;
        QPushButton *loadButton = nullptr;
        QLabel *infoLabel = nullptr;
    };

    void buildUi();
    QWidget *buildSlot(int slot, const QString &title);
    void buildMergeTab();
    void buildDiffTab();

    void onBrowse(int slot);
    void onLoad(int slot);
    void onFormatChanged(int slot);
    void onMerge();
    void onCompare();
    void exportAs(ImageFormat format);

    void loadSlot(int slot, const QString &path);
    void applyLoaded(int slot, const LoadedImage &loaded);
    void applyMerge(const MergeResult &result);
    void applyComparison(const ImageComparison &comparison);
    void invalidateResults();
    void fillConflictTable(const MergeResult &result);
    void fillDiffTable(const ImageComparison &comparison);
    void updateActions();

    void showError(const QString &message);
    void clearError();
    void showStatus(const QString &message);
    QString lastDir(const QString &key) const;
    void rememberDir(const QString &key, const QString &path);
    ImageFormat slotFormat(int slot) const;
    SlotWidgets &slotWidgets(int slot);

    IFwmergeApi &m_api;
    FwmergePickers m_pickers;
    std::shared_ptr<Settings> m_settings;

    std::optional<SparseImage> m_images[2];
    ImageInfo m_infos[2];
    std::optional<SparseImage> m_merged;
    std::optional<MergeResult> m_mergeResult;
    std::optional<ImageComparison> m_comparison;

    SlotWidgets m_slots[2];
    QComboBox *m_policyCombo = nullptr;
    QPushButton *m_mergeButton = nullptr;
    QPushButton *m_compareButton = nullptr;
    QTabWidget *m_tabs = nullptr;
    QLabel *m_mergeSummary = nullptr;
    QLabel *m_mergeNote = nullptr;
    QTableWidget *m_conflictTable = nullptr;
    QLabel *m_diffSummary = nullptr;
    QLabel *m_diffNote = nullptr;
    QTableWidget *m_diffTable = nullptr;
    QLineEdit *m_exportBaseEdit = nullptr;
    QComboBox *m_gapCombo = nullptr;
    QPushButton *m_exportHexButton = nullptr;
    QPushButton *m_exportBinButton = nullptr;
    QLabel *m_statusLabel = nullptr;
    QLabel *m_errorLabel = nullptr;
};

} // namespace egt::fwmerge
