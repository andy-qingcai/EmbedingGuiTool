#pragma once

#include "tools/probe/application/Dtos.h"
#include "tools/probe/application/ProbeApi.h"
#include "tools/probe/domain/ProbeTypes.h"

#include <QWidget>

#include <functional>

class Settings;

class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;

namespace egt::probe {

/// The debug-probe pane: choose pyOCD/OpenOCD, edit the executable and
/// target/board (or OpenOCD config), start/stop the external GDB Server, and
/// flash/verify an image.
///
/// Everything process-related goes through the injected `ProbeApi`; this
/// widget never launches a process, opens a probe or writes a log file itself.
/// Starting the server and flashing are two separate user actions, and the
/// flash action always asks for confirmation naming backend, target and image.
/// Constructing the pane reads `probe/*` settings but starts nothing and
/// writes nothing.
class ProbePane final : public QWidget {
    Q_OBJECT
public:
    /// Returns the chosen image path, or an empty string when cancelled.
    using ImagePicker = std::function<QString(QWidget *)>;

    static constexpr int LogBlockLimit = 2000;
    static constexpr int NoticeMs = 5000;

    explicit ProbePane(ProbeApi *api, Settings *settings = nullptr,
                       QWidget *parent = nullptr);
    ProbePane(ProbeApi *api, Settings *settings, ImagePicker imagePicker,
              QWidget *parent = nullptr);
    ~ProbePane() override;

    /// The configuration currently shown in the fields.
    ProbeConfig configFromFields() const;
    ProbeSnapshot snapshot() const;

    /// Drop the facade pointer (the module is deactivating).
    void detachApi();
    /// Drop the settings pointer before the owner releases it.
    void detachSettings();

public slots:
    void applySnapshot(const egt::probe::ProbeSnapshot &snapshot);
    void applyLog(const egt::probe::ProbeLogEvent &event);
    void showOverflow(int dropped);

private slots:
    void onBackendChanged();
    void onStartClicked();
    void onStopClicked();
    void onFlashClicked();
    void onBrowseImageClicked();

private:
    void buildUi();
    void loadSettings();
    ProbeBackend selectedBackend() const;
    void updateBackendRows();
    void refreshControls();
    void applyStatus();
    void setError(const QString &message);
    void clearError();
    void showNotice(const QString &message);
    void appendLogLine(qint64 timestampNs, const QString &level, const QString &message);
    void persistConnection(const ProbeConfig &config);
    void persistFlash(const ProbeConfig &config);
    QString confirmationText(const ProbeConfig &config) const;

    ProbeApi *m_api = nullptr;
    Settings *m_settings = nullptr;
    ImagePicker m_imagePicker;
    ProbeSnapshot m_snapshot;

    QComboBox *m_backendCombo = nullptr;
    QLineEdit *m_executableEdit = nullptr;
    QWidget *m_targetRow = nullptr;
    QLineEdit *m_targetEdit = nullptr;
    QWidget *m_configRow = nullptr;
    QLineEdit *m_configEdit = nullptr;
    QSpinBox *m_portSpin = nullptr;
    QPushButton *m_startButton = nullptr;
    QPushButton *m_stopButton = nullptr;
    QLabel *m_statusLabel = nullptr;
    QLabel *m_messageLabel = nullptr;
    QLabel *m_hintLabel = nullptr;

    QLineEdit *m_imageEdit = nullptr;
    QPushButton *m_browseImageButton = nullptr;
    QPushButton *m_flashButton = nullptr;

    QLabel *m_logPathLabel = nullptr;
    QPlainTextEdit *m_log = nullptr;

    QLabel *m_errorLabel = nullptr;
    QLabel *m_noticeLabel = nullptr;
};

} // namespace egt::probe
