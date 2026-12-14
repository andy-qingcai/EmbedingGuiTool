#pragma once

#include "tools/bus/application/Types.h"

#include <QWidget>

#include <functional>

class QComboBox;
class QLabel;
class QPushButton;
class QSpinBox;
class QTableWidget;
class Settings;

namespace egt::bus {

class IBusApi;

/// "1.234567 s", "12.345 ms", "123.456 µs", "123 ns".
QString formatCaptureTime(double seconds);
/// Thousands-separated integer ("1,234,567").
QString formatCount(qint64 value);

/// The bus-analysis pane: capture source bar (CSV/VCD), protocol/channel
/// configuration, decode action, event table and a summary/error area.
///
/// Everything data-related goes through the injected IBusApi; this widget
/// opens no file itself, parses no capture and holds no Capture. The snapshot
/// carries at most the service's event cap, and the table further shows only
/// the first kMaxShownEvents rows so a huge capture cannot freeze the GUI.
///
/// Constructing the pane touches no file, opens no port and writes no
/// settings: settings are read once and written only from user actions
/// ("打开", "解码", "导出").
class BusPane final : public QWidget {
    Q_OBJECT
public:
    /// Returns the chosen path, or an empty string when the user cancelled.
    using FilePicker = std::function<QString(QWidget *)>;
    /// Returns the chosen export path, or an empty string when cancelled.
    using ExportPicker = std::function<QString(QWidget *, const QString &suggestedName)>;

    static constexpr int kMaxShownEvents = 5000;

    explicit BusPane(IBusApi &api, Settings *settings = nullptr, QWidget *parent = nullptr);
    BusPane(IBusApi &api, Settings *settings, FilePicker filePicker, ExportPicker exportPicker,
            QWidget *parent = nullptr);
    ~BusPane() override;

public slots:
    /// Take one published snapshot (called on the GUI thread by the bridge).
    void applySnapshot(const egt::bus::BusSnapshotPtr &snapshot);
    /// The GUI fell behind; say so instead of pretending every state was shown.
    void onSnapshotsDropped(int count);

public:
    BusSnapshotPtr snapshot() const { return m_snapshot; }

    /// Configuration built from the current widgets. Returns an empty string
    /// through `error` for an invalid combination; the config is still
    /// returned so tests can inspect it.
    BusDecodeConfig configFromUi(QString *error = nullptr) const;

    /// Write the shown events as UTF-8-BOM CSV. Returns false + error.
    bool exportCsv(const QString &path, QString *error = nullptr) const;

    QString messageText() const;
    QString errorText() const;
    QString noticeText() const;

    QPushButton *openButton() const { return m_openButton; }
    QPushButton *decodeButton() const { return m_decodeButton; }
    QPushButton *exportButton() const { return m_exportButton; }
    QLabel *sourceLabel() const { return m_sourceLabel; }
    QLabel *summaryLabel() const { return m_summaryLabel; }
    QLabel *statsLabel() const { return m_statsLabel; }
    QLabel *messageLabel() const { return m_messageLabel; }
    QLabel *errorLabel() const { return m_errorLabel; }
    QLabel *noticeLabel() const { return m_noticeLabel; }
    QComboBox *formatCombo() const { return m_formatCombo; }
    QComboBox *protocolCombo() const { return m_protocolCombo; }
    QComboBox *uartChannelCombo() const { return m_uartChannelCombo; }
    QSpinBox *baudSpin() const { return m_baudSpin; }
    QComboBox *dataBitsCombo() const { return m_dataBitsCombo; }
    QComboBox *parityCombo() const { return m_parityCombo; }
    QComboBox *stopBitsCombo() const { return m_stopBitsCombo; }
    QComboBox *i2cSclCombo() const { return m_i2cSclCombo; }
    QComboBox *i2cSdaCombo() const { return m_i2cSdaCombo; }
    QComboBox *spiSclkCombo() const { return m_spiSclkCombo; }
    QComboBox *spiMosiCombo() const { return m_spiMosiCombo; }
    QComboBox *spiMisoCombo() const { return m_spiMisoCombo; }
    QComboBox *spiCsCombo() const { return m_spiCsCombo; }
    QComboBox *spiModeCombo() const { return m_spiModeCombo; }
    QSpinBox *spiBitsSpin() const { return m_spiBitsSpin; }
    QComboBox *spiOrderCombo() const { return m_spiOrderCombo; }
    QTableWidget *eventsTable() const { return m_eventsTable; }

private slots:
    void onOpen();
    void onDecode();
    void onExport();
    void onProtocolChanged();

private:
    struct SavedConfig {
        QString uartChannel;
        QString i2cScl;
        QString i2cSda;
        QString spiSclk;
        QString spiMosi;
        QString spiMiso;
        QString spiCs;
    };

    void buildUi();
    void applySettings();
    void persistSettings(const BusDecodeConfig &config);
    void persistFormat(CaptureFormat format);
    void persistLastPath(const QString &path);
    void persistLastExportDir(const QString &path);
    CaptureFormat formatFromUi() const;
    void syncChannels();
    void syncStatus();
    void syncTable();
    void showError(const QString &text);
    void showNotice(const QString &text);
    void clearMessages();
    QString suggestedExportName() const;

    IBusApi &m_api;
    Settings *m_settings = nullptr;
    FilePicker m_filePicker;
    ExportPicker m_exportPicker;
    BusSnapshotPtr m_snapshot;
    QStringList m_filledChannels;
    QString m_lastPath;
    QString m_lastExportDir;
    SavedConfig m_saved;
    int m_droppedSnapshots = 0;

    QPushButton *m_openButton = nullptr;
    QPushButton *m_exportButton = nullptr;
    QPushButton *m_decodeButton = nullptr;
    QComboBox *m_formatCombo = nullptr;
    QLabel *m_sourceLabel = nullptr;
    QLabel *m_summaryLabel = nullptr;
    QLabel *m_statsLabel = nullptr;
    QLabel *m_messageLabel = nullptr;
    QLabel *m_errorLabel = nullptr;
    QLabel *m_noticeLabel = nullptr;

    QComboBox *m_protocolCombo = nullptr;
    QWidget *m_uartRow = nullptr;
    QWidget *m_i2cRow = nullptr;
    QWidget *m_spiRow = nullptr;

    QComboBox *m_uartChannelCombo = nullptr;
    QSpinBox *m_baudSpin = nullptr;
    QComboBox *m_dataBitsCombo = nullptr;
    QComboBox *m_parityCombo = nullptr;
    QComboBox *m_stopBitsCombo = nullptr;

    QComboBox *m_i2cSclCombo = nullptr;
    QComboBox *m_i2cSdaCombo = nullptr;

    QComboBox *m_spiSclkCombo = nullptr;
    QComboBox *m_spiMosiCombo = nullptr;
    QComboBox *m_spiMisoCombo = nullptr;
    QComboBox *m_spiCsCombo = nullptr;
    QComboBox *m_spiModeCombo = nullptr;
    QSpinBox *m_spiBitsSpin = nullptr;
    QComboBox *m_spiOrderCombo = nullptr;

    QTableWidget *m_eventsTable = nullptr;
};

} // namespace egt::bus
