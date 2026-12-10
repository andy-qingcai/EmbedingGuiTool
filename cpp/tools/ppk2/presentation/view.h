#pragma once

#include "tools/ppk2/application/facade.h"
#include "tools/ppk2/presentation/envelope.h"

#include <QWidget>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QSpinBox;

namespace egt::ppk2::presentation {

class PowerChart;

/// Asks the user to confirm one hardware supply action (title, message).
using Confirmer = std::function<bool(const QString &title, const QString &message)>;
/// Shows a notice the user must see (title, message).
using Notifier = std::function<void(const QString &title, const QString &message)>;

/// The production confirmation: a modal question (tests inject a stub).
bool defaultConfirmer(const QString &title, const QString &message);
/// The production notice: a modal warning (tests inject a stub).
void defaultNotifier(const QString &title, const QString &message);

/// The PPK2 pane: controls, live current curve and statistics.
///
/// Everything that changes device behaviour goes through the injected Ppk2Api
/// facade; this widget holds no probe logic and never touches infrastructure.
/// Hardware power actions (DUT power on, changing the source voltage while the
/// DUT is powered) go through `confirmer` first. The device RESET command is
/// deliberately not offered.
class Ppk2ToolPane : public QWidget {
    Q_OBJECT
public:
    explicit Ppk2ToolPane(std::shared_ptr<application::Ppk2Api> api,
                          Confirmer confirmer = {}, Notifier notifier = {},
                          QWidget *parent = nullptr);
    ~Ppk2ToolPane() override;

    void applyBatch(const application::SampleBatch &batch);
    void applySnapshot(const application::ProbeSnapshot &snapshot);
    void applyStats(const application::ProbeSnapshot &snapshot);
    void showOverflow(int dropped);

    QString errorText() const;
    bool errorVisible() const;

private:
    void buildUi();
    void applySnapshotControls(const application::ProbeSnapshot &snapshot);
    void applyStatsValues(const domain::PowerStats &stats);
    void updateCaptureLabel(const application::ProbeSnapshot &snapshot);
    void syncCombo(QComboBox *combo, int value);
    bool refreshAllowed() const;
    void onDevicesReady(const QList<application::ProbeInfo> &devices,
                        const QString &failure);
    std::optional<QString> selectedPort() const;
    std::optional<int> currentRange() const;
    bool dutPowered() const;
    QString portForMessage() const;
    int voltageForMessage() const;
    void showError(const QString &message);
    void clearError();

    // slots (kept as private methods: they are wired with lambdas)
    void onRefreshClicked();
    void onConnectClicked();
    void onDisconnectClicked();
    void onModeChanged();
    void onSetVoltageClicked();
    void onDutPowerClicked();
    void onVddChanged(int millivolts);
    void onSpikeToggled(bool on);
    void onRangeChanged();
    void onStartClicked();
    void onStopClicked();
    void onWindowChanged();

    std::shared_ptr<application::Ppk2Api> m_api;
    Confirmer m_confirmer;
    Notifier m_notifier;
    std::shared_ptr<std::atomic<bool>> m_alive = std::make_shared<std::atomic<bool>>(true);
    application::ProbeSnapshot m_snapshot;
    QString m_lastSelectedPort;
    bool m_enumerating = false;
    bool m_refreshConfirmed = false;
    EnvelopeBuffer m_envelope;

    QLabel *m_statusBadge = nullptr;
    QLabel *m_deviceLabel = nullptr;
    QComboBox *m_deviceCombo = nullptr;
    QPushButton *m_refreshButton = nullptr;
    QPushButton *m_connectButton = nullptr;
    QPushButton *m_disconnectButton = nullptr;
    QComboBox *m_modeCombo = nullptr;
    QSpinBox *m_sourceSpin = nullptr;
    QPushButton *m_setVoltageButton = nullptr;
    QPushButton *m_dutButton = nullptr;
    QSpinBox *m_vddSpin = nullptr;
    QCheckBox *m_spikeCheckbox = nullptr;
    QComboBox *m_rangeCombo = nullptr;
    QPushButton *m_startButton = nullptr;
    QPushButton *m_stopButton = nullptr;
    PowerChart *m_chart = nullptr;
    QComboBox *m_windowCombo = nullptr;
    QComboBox *m_refreshCombo = nullptr;
    QCheckBox *m_logCheckbox = nullptr;
    QLabel *m_samplesLabel = nullptr;
    QLabel *m_durationLabel = nullptr;
    QLabel *m_meanLabel = nullptr;
    QLabel *m_minLabel = nullptr;
    QLabel *m_maxLabel = nullptr;
    QLabel *m_chargeLabel = nullptr;
    QLabel *m_energyLabel = nullptr;
    QLabel *m_missedLabel = nullptr;
    QLabel *m_rateLabel = nullptr;
    QLabel *m_captureLabel = nullptr;
    QLabel *m_selectionLabel = nullptr;
    QLabel *m_uncalLabel = nullptr;
    QLabel *m_noticeLabel = nullptr;
    QLabel *m_powerNoticeLabel = nullptr;
    QLabel *m_errorLabel = nullptr;
};

/// The initial snapshot a pane renders before any event arrives.
application::ProbeSnapshot makeDisconnectedSnapshot();

} // namespace egt::ppk2::presentation
