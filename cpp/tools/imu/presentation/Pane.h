#pragma once

#include "tools/imu/application/Dtos.h"
#include "tools/imu/application/Facade.h"

#include <QVariant>
#include <QWidget>

class QComboBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class Settings;

namespace egt::imu::presentation {

class ImuChart;

/// The tool's only pane: source selection, live readouts, two QPainter
/// time-series, device commands and a bounded log.
///
/// It never opens a port by itself: the serial combo only lists sessions the
/// serial tool already reported, and the "open" button goes through a dialog
/// that warns about DTR/RTS. Every facade call is wrapped so no exception can
/// escape a Qt slot. Settings are only written from user actions, never from the
/// constructor.
class ImuPane final : public QWidget {
    Q_OBJECT
public:
    explicit ImuPane(application::ImuApi *api, Settings *settings = nullptr,
                     QWidget *parent = nullptr);
    ~ImuPane() override;

    void applySnapshot(const application::ImuSnapshot &snapshot);
    void applyOutcome(const application::CommandOutcome &outcome);
    void appendLog(const QString &line);
    void showOverflow(int dropped);

    /// Demo entry point used by the module/shell: start the 200 Hz simulator.
    void startSimulatorDemo();

    // Public for GUI tests.
    QComboBox *sourceCombo = nullptr;
    QPushButton *refreshButton = nullptr;
    QPushButton *attachButton = nullptr;
    QPushButton *openButton = nullptr;
    QPushButton *detachButton = nullptr;
    QComboBox *simRateCombo = nullptr;
    QPushButton *simStartButton = nullptr;
    QPushButton *simStopButton = nullptr;

    QPushButton *startStreamButton = nullptr;
    QPushButton *stopStreamButton = nullptr;
    QPushButton *saveParamsButton = nullptr;
    QPushButton *recenterButton = nullptr;
    QPushButton *gyroCalButton = nullptr;
    QPushButton *accelCalButton = nullptr;
    QPushButton *clearErrorsButton = nullptr;
    QSpinBox *gyroCalSpin = nullptr;

    QLabel *sourceStatus = nullptr;
    QLabel *gyroLabels[3] = {nullptr, nullptr, nullptr};
    QLabel *accelLabels[3] = {nullptr, nullptr, nullptr};
    QLabel *accelNormLabel = nullptr;
    QLabel *tempLabel = nullptr;
    QLabel *rateLabel = nullptr;
    QLabel *deviceRateLabel = nullptr;
    QLabel *seqLabel = nullptr;
    QLabel *lostLabel = nullptr;
    QLabel *crcLabel = nullptr;
    QLabel *badFrameLabel = nullptr;
    QLabel *deviceStateLabel = nullptr;
    QLabel *errorFlagsLabel = nullptr;
    QLabel *versionLabel = nullptr;
    QLabel *uptimeLabel = nullptr;
    QLabel *rollLabel = nullptr;
    QLabel *pitchLabel = nullptr;
    QLabel *yawLabel = nullptr;
    QLabel *lastOutcomeLabel = nullptr;
    QLabel *errorLabel = nullptr;

    ImuChart *gyroChart = nullptr;
    ImuChart *accelChart = nullptr;
    QPlainTextEdit *logView = nullptr;

private slots:
    void refreshSources();
    void attachSelected();
    void openSerial();
    void detachSource();
    void startSimulator();
    void stopSimulator();
    void sendStartStream();
    void sendStopStream();
    void sendSaveParams();
    void sendRecenter();
    void sendGyroCal();
    void sendAccelCal();
    void sendClearErrors();

private:
    void sendAction(application::CommandAction action, int arg = 0);
    void showError(const QString &message);
    void saveSetting(const QString &key, const QVariant &value);
    void updateCommandEnabled();
    QString selectedSourceId() const;

    application::ImuApi *m_api = nullptr;
    Settings *m_settings = nullptr;
    bool m_hasSource = false;
    bool m_simulatorActive = false;
    QString m_savedSource;
};

} // namespace egt::imu::presentation
