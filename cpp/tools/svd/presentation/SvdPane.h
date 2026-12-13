#pragma once

#include "tools/svd/application/SvdApi.h"

#include <QWidget>

#include <functional>

class Settings;
class QLabel;
class QLineEdit;
class QPushButton;
class QTabWidget;
class QTableWidget;
class QTreeWidget;
class QTreeWidgetItem;

namespace egt::svd {

/// The SVD pane: open a CMSIS-SVD file, browse peripherals/registers/fields,
/// decode a hex value, reverse-look-up an absolute address, and diff an old and
/// a new value.
///
/// Everything data-related goes through the injected ISvdApi; this widget never
/// opens, reads or parses a file itself. Constructing the pane touches no file
/// and writes no settings. The last successful path is remembered under
/// `svd/lastPath` only after a successful load.
class SvdPane final : public QWidget, public ISvdListener {
    Q_OBJECT
public:
    using FilePicker = std::function<QString(QWidget *)>;

    static constexpr int kMaxPeripheralRows = 5000;
    static constexpr int kMaxRegisterRows = 5000;
    static constexpr int kMaxFieldRows = 2000;
    static constexpr int kMaxDecodeRows = 2000;
    static constexpr int kMaxLookupRows = 200;
    static constexpr int kMaxDiffRows = 2000;

    explicit SvdPane(ISvdApi &api, ::Settings *settings, QWidget *parent = nullptr,
                     FilePicker filePicker = {});
    ~SvdPane() override;

    void onSnapshot(const SvdSnapshotPtr &snapshot) override;

    /// Same as onSnapshot; kept as a named entry point for the module/tests.
    void applySnapshot(const SvdSnapshotPtr &snapshot);

    /// Load a path without opening the file dialog (module/tests use this).
    void openPath(const QString &path);

    // Accessors for tests and for the module's initial state check.
    QTreeWidget *peripheralTree() const { return m_peripheralTree; }
    QTableWidget *registerTable() const { return m_registerTable; }
    QTableWidget *fieldTable() const { return m_fieldTable; }
    QTableWidget *decodeTable() const { return m_decodeTable; }
    QTableWidget *lookupTable() const { return m_lookupTable; }
    QTableWidget *diffTable() const { return m_diffTable; }
    QLineEdit *filterEdit() const { return m_filterEdit; }
    QLineEdit *decodeInput() const { return m_decodeInput; }
    QLineEdit *addressInput() const { return m_addressInput; }
    QLineEdit *diffOldInput() const { return m_diffOldInput; }
    QLineEdit *diffNewInput() const { return m_diffNewInput; }
    QPushButton *openButton() const { return m_openButton; }
    QPushButton *reloadButton() const { return m_reloadButton; }
    QPushButton *decodeButton() const { return m_decodeButton; }
    QPushButton *lookupButton() const { return m_lookupButton; }
    QPushButton *diffButton() const { return m_diffButton; }
    QLabel *statusLabel() const { return m_statusLabel; }
    QLabel *noticeLabel() const { return m_noticeLabel; }
    QLabel *sourceLabel() const { return m_sourceLabel; }
    QString statusText() const;

private slots:
    void onOpenClicked();
    void onReloadClicked();
    void onFilterChanged(const QString &text);
    void onPeripheralSelectionChanged();
    void onRegisterSelectionChanged();
    void onDecodeClicked();
    void onLookupClicked();
    void onAddressRowActivated(int row, int column);
    void onDiffClicked();

private:
    void buildUi();
    QWidget *buildRegisterPage();
    QWidget *buildDecodePage();
    QWidget *buildLookupPage();
    QWidget *buildDiffPage();

    void rebuildPeripherals(const Device &device);
    void fillRegisters(const Peripheral &peripheral);
    void fillFields(const Register &reg);
    void clearDeviceViews();
    void clearRegisterViews();
    void updateNotices(const SvdSnapshot &snapshot);
    void showStatus(const QString &text, bool error = false);
    void persistLastPath(const QString &path);

    bool currentRegister(QString *peripheral, QString *reg) const;
    void selectRegister(const QString &peripheral, const QString &reg);
    void applyRegisterContext(const Register &reg);

    ISvdApi &m_api;
    ::Settings *m_settings = nullptr;
    FilePicker m_filePicker;

    SvdSnapshotPtr m_snapshot;
    DevicePtr m_appliedDevice;
    QString m_lastPath;
    QString m_currentPeripheral;
    QString m_currentRegister;

    QPushButton *m_openButton = nullptr;
    QPushButton *m_reloadButton = nullptr;
    QLabel *m_sourceLabel = nullptr;
    QLabel *m_statusLabel = nullptr;
    QLabel *m_noticeLabel = nullptr;
    QLineEdit *m_filterEdit = nullptr;

    QTreeWidget *m_peripheralTree = nullptr;
    QTabWidget *m_tabs = nullptr;

    QTableWidget *m_registerTable = nullptr;
    QTableWidget *m_fieldTable = nullptr;
    QLabel *m_registerNotice = nullptr;
    QLabel *m_fieldNotice = nullptr;
    QLabel *m_fieldDetail = nullptr;

    QLabel *m_decodeContext = nullptr;
    QLineEdit *m_decodeInput = nullptr;
    QPushButton *m_decodeButton = nullptr;
    QLabel *m_decodeSummary = nullptr;
    QTableWidget *m_decodeTable = nullptr;

    QLineEdit *m_addressInput = nullptr;
    QPushButton *m_lookupButton = nullptr;
    QLabel *m_lookupSummary = nullptr;
    QTableWidget *m_lookupTable = nullptr;

    QLabel *m_diffContext = nullptr;
    QLineEdit *m_diffOldInput = nullptr;
    QLineEdit *m_diffNewInput = nullptr;
    QPushButton *m_diffButton = nullptr;
    QLabel *m_diffSummary = nullptr;
    QTableWidget *m_diffTable = nullptr;
};

} // namespace egt::svd
