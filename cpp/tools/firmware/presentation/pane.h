#pragma once

#include "tools/firmware/application/dtos.h"

#include <QString>
#include <QStringList>
#include <QWidget>

#include <functional>
#include <optional>

class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;
class QTabWidget;

class TestFirmware;

namespace egt::firmware {

class IFirmwareApi;

/// A fixed-width address: 8 hex digits up to 32 bits, 16 above.
QString formatHex(quint64 value);

/// "1,024 B"; an unknown size is "—".
QString formatSize(std::optional<quint64> value);

/// A signed size change: "+16 B", "-8 B", "0 B"; "—" when unknown.
QString formatDelta(std::optional<qint64> value);

/// "ALLOC|EXEC", or "—" when there are no flags.
QString formatFlags(const QStringList &names);

/// The firmware pane: file buttons, source label and four tabs.
///
/// Everything data-related goes through the injected IFirmwareApi; this widget
/// never opens, reads or parses a file itself and holds no domain state beyond
/// the snapshot it was handed. The four tabs are the four questions an
/// embedded developer asks of a build:
///
/// * 概览 - what kind of image is it, where does it start, how big is it,
///   which symbols take the space;
/// * 内存 - program headers and sections (or the map's memory regions and
///   sections) with address, size and permissions;
/// * 符号 - every named symbol, filterable and sortable, capped at
///   kSymbolRowLimit rows with an explicit truncation notice;
/// * 对比 - the current image against a baseline: totals, section growth and
///   the symbols that grew or disappeared.
///
/// The file-open dialog is the only I/O trigger. Constructing the pane touches
/// no file, opens no port and writes no settings.
class FirmwarePane final : public QWidget {
    Q_OBJECT
public:
    /// Returns the chosen path, or an empty string when the user cancelled.
    using FilePicker = std::function<QString(QWidget *)>;

    struct Pickers {
        FilePicker elf;
        FilePicker map;
        FilePicker baseline;
    };

    static constexpr int kSymbolRowLimit = 5000;
    static constexpr int kTopSymbolLimit = 20;

    explicit FirmwarePane(IFirmwareApi &api, QWidget *parent = nullptr);
    FirmwarePane(IFirmwareApi &api, Pickers pickers, QWidget *parent = nullptr);
    ~FirmwarePane() override;

public slots:
    /// Take one published snapshot (called on the GUI thread by the bridge).
    void applySnapshot(const egt::firmware::FirmwareSnapshot &snapshot);
    /// The GUI fell behind; say so instead of pretending every state was shown.
    void onSnapshotsDropped(int count);

private slots:
    void onOpenElf();
    void onOpenMap();
    void onCompare();
    void onClearBaseline();
    void onFilterChanged();
    void onDiffFilterChanged();

private:
    friend class ::TestFirmware;

    void buildUi();
    QWidget *buildOverviewPage();
    QWidget *buildMemoryPage();
    QWidget *buildSymbolsPage();
    QWidget *buildComparePage();

    void pickAndLoad(const QString &kind, const FilePicker &picker);
    void requestLoad(const QString &kind, const QString &path);

    void applyElf(const ElfReport &report);
    void applyMap(const MapReport &report);
    void fillTopElf(const QList<ElfSymbol> &symbols);
    void fillTopMap(const QList<MapSymbol> &symbols);
    void fillMemoryElf(const ElfReport &report);
    void fillMemoryMap(const MapReport &report);
    void renderSymbols();
    void fillSymbolRowElf(int row, const ElfSymbol &symbol);
    void fillSymbolRowMap(int row, const MapSymbol &symbol);

    void applyDiff(const FirmwareSnapshot &snapshot);
    void fillDiff(const FirmwareDiff &diff, const FirmwareSnapshot &snapshot);
    void clearDiff();
    void fillTotals(const QList<TotalDelta> &totals);
    void fillTopGrowth(const QList<SymbolDelta> &symbols);
    void fillSectionDeltas(const QList<SectionDelta> &sections);
    void renderDiffSymbols();
    void fillDiffSymbolRow(int row, const SymbolDelta &symbol);

    void updateSource(const FirmwareSnapshot &snapshot);
    void updateActions(const FirmwareSnapshot &snapshot);
    void showEmpty();
    void showError(const QString &message);
    void clearError();

    IFirmwareApi &m_api;
    FilePicker m_elfPicker;
    FilePicker m_mapPicker;
    FilePicker m_baselinePicker;

    FirmwareSnapshot m_snapshot;
    QString m_symbolKind;
    QList<ElfSymbol> m_elfSymbols;
    QList<MapSymbol> m_mapSymbols;
    QList<SymbolDelta> m_diffSymbols;

    QPushButton *m_openElfButton = nullptr;
    QPushButton *m_openMapButton = nullptr;
    QPushButton *m_compareButton = nullptr;
    QPushButton *m_clearBaselineButton = nullptr;
    QLabel *m_sourceLabel = nullptr;
    QLabel *m_statusLabel = nullptr;
    QLabel *m_errorLabel = nullptr;
    QTabWidget *m_tabs = nullptr;

    QLabel *m_overviewEmpty = nullptr;
    QWidget *m_overviewContent = nullptr;
    QLabel *m_kindValue = nullptr;
    QLabel *m_machineValue = nullptr;
    QLabel *m_typeValue = nullptr;
    QLabel *m_entryValue = nullptr;
    QLabel *m_classValue = nullptr;
    QLabel *m_flagsValue = nullptr;
    QLabel *m_osabiValue = nullptr;
    QLabel *m_buildIdValue = nullptr;
    QLabel *m_pathValue = nullptr;
    QLabel *m_countsValue = nullptr;
    QLabel *m_allocValue = nullptr;
    QLabel *m_symbolSectionsValue = nullptr;
    QTableWidget *m_topTable = nullptr;

    QLabel *m_memoryEmpty = nullptr;
    QWidget *m_memoryContent = nullptr;
    QTableWidget *m_memoryTable = nullptr;
    QLabel *m_segmentLabel = nullptr;
    QTableWidget *m_segmentTable = nullptr;

    QLabel *m_symbolsEmpty = nullptr;
    QWidget *m_symbolsContent = nullptr;
    QLineEdit *m_filterEdit = nullptr;
    QLabel *m_symbolCountLabel = nullptr;
    QLabel *m_symbolNoteLabel = nullptr;
    QTableWidget *m_symbolTable = nullptr;

    QLabel *m_compareEmpty = nullptr;
    QWidget *m_compareContent = nullptr;
    QLabel *m_diffCurrentValue = nullptr;
    QLabel *m_diffBaselineValue = nullptr;
    QLabel *m_diffCountsLabel = nullptr;
    QTableWidget *m_diffTotalsTable = nullptr;
    QTableWidget *m_diffTopTable = nullptr;
    QTableWidget *m_diffSectionTable = nullptr;
    QLineEdit *m_diffFilterEdit = nullptr;
    QLabel *m_diffSymbolCountLabel = nullptr;
    QLabel *m_diffSymbolNoteLabel = nullptr;
    QTableWidget *m_diffSymbolTable = nullptr;
};

} // namespace egt::firmware
