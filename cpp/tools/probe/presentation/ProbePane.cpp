#include "tools/probe/presentation/ProbePane.h"

#include "core/Settings.h"

#include <QComboBox>
#include <QDateTime>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

#include <stdexcept>

namespace egt::probe {

namespace {

constexpr char ErrorColor[] = "#cf222e";
constexpr char NoticeColor[] = "#9a6700";
constexpr char HintText[] =
    "自制 Pico debugprobe / DAPLink 等 CMSIS-DAP 探针可以用 pyocd gdbserver "
    "暴露给本工具；本工具不直接访问 USB，只启动外部的 pyOCD / OpenOCD 命令。"
    "启动 GDB Server 与烧录是两个独立动作；烧录会擦写目标 Flash，开始前请先停止 GDB Server。";

QString levelText(const QString &level)
{
    if (level == QLatin1String("error")) {
        return QStringLiteral("错误");
    }
    if (level == QLatin1String("warning")) {
        return QStringLiteral("警告");
    }
    return QStringLiteral("信息");
}

QString timestampText(qint64 timestampNs)
{
    const QDateTime moment = QDateTime::fromMSecsSinceEpoch(timestampNs / 1000000);
    return moment.toString(QStringLiteral("HH:mm:ss.zzz"));
}

QLabel *styledLabel(const QString &text, const QString &color)
{
    auto *label = new QLabel(text);
    label->setWordWrap(true);
    label->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(color));
    return label;
}

} // namespace

ProbePane::ProbePane(ProbeApi *api, Settings *settings, QWidget *parent)
    : ProbePane(
          api, settings,
          [](QWidget *owner) {
              return QFileDialog::getOpenFileName(
                  owner, QStringLiteral("选择要烧录的镜像"), QString(),
                  QStringLiteral("镜像文件 (*.bin *.hex *.elf);;所有文件 (*)"));
          },
          parent)
{
}

ProbePane::ProbePane(ProbeApi *api, Settings *settings, ImagePicker imagePicker,
                     QWidget *parent)
    : QWidget(parent), m_api(api), m_settings(settings), m_imagePicker(std::move(imagePicker))
{
    if (m_api == nullptr) {
        throw std::invalid_argument("ProbePane needs an api");
    }
    setObjectName(QStringLiteral("probe.main"));
    buildUi();
    loadSettings();
    refreshControls();
    applyStatus();
}

ProbePane::~ProbePane() = default;

void ProbePane::buildUi()
{
    auto *layout = new QVBoxLayout(this);

    // -- external GDB Server --------------------------------------------------
    auto *serverGroup = new QGroupBox(QStringLiteral("外部 GDB Server（pyOCD / OpenOCD）"), this);
    auto *form = new QFormLayout();

    m_backendCombo = new QComboBox(serverGroup);
    m_backendCombo->setObjectName(QStringLiteral("probe-backend"));
    m_backendCombo->addItem(QStringLiteral("pyOCD"), static_cast<int>(ProbeBackend::PyOcd));
    m_backendCombo->addItem(QStringLiteral("OpenOCD"), static_cast<int>(ProbeBackend::OpenOcd));
    form->addRow(QStringLiteral("后端"), m_backendCombo);

    m_executableEdit = new QLineEdit(serverGroup);
    m_executableEdit->setObjectName(QStringLiteral("probe-executable"));
    m_executableEdit->setPlaceholderText(QStringLiteral("pyocd 或绝对路径"));
    m_executableEdit->setMinimumWidth(280);
    form->addRow(QStringLiteral("可执行文件"), m_executableEdit);

    m_targetRow = new QWidget(serverGroup);
    m_targetRow->setObjectName(QStringLiteral("probe-target-row"));
    auto *targetLayout = new QHBoxLayout(m_targetRow);
    targetLayout->setContentsMargins(0, 0, 0, 0);
    auto *targetLabel = new QLabel(QStringLiteral("目标/板型（--target）"), m_targetRow);
    targetLabel->setMinimumWidth(150);
    targetLayout->addWidget(targetLabel);
    m_targetEdit = new QLineEdit(m_targetRow);
    m_targetEdit->setObjectName(QStringLiteral("probe-target"));
    m_targetEdit->setPlaceholderText(QStringLiteral("例如 rp2040 / nrf52840 / 板型名"));
    targetLayout->addWidget(m_targetEdit, 1);
    form->addRow(m_targetRow);

    m_configRow = new QWidget(serverGroup);
    m_configRow->setObjectName(QStringLiteral("probe-config-row"));
    auto *configLayout = new QHBoxLayout(m_configRow);
    configLayout->setContentsMargins(0, 0, 0, 0);
    auto *configLabel = new QLabel(QStringLiteral("OpenOCD 配置（-f）"), m_configRow);
    configLabel->setMinimumWidth(150);
    configLayout->addWidget(configLabel);
    m_configEdit = new QLineEdit(m_configRow);
    m_configEdit->setObjectName(QStringLiteral("probe-openocd-config"));
    m_configEdit->setPlaceholderText(QStringLiteral("例如 board/rp2040.cfg"));
    configLayout->addWidget(m_configEdit, 1);
    form->addRow(m_configRow);

    m_portSpin = new QSpinBox(serverGroup);
    m_portSpin->setObjectName(QStringLiteral("probe-gdb-port"));
    m_portSpin->setRange(1, 65535);
    m_portSpin->setValue(DefaultGdbPort);
    form->addRow(QStringLiteral("GDB 端口"), m_portSpin);

    m_startButton = new QPushButton(QStringLiteral("启动 GDB Server"), serverGroup);
    m_startButton->setObjectName(QStringLiteral("probe-start"));
    m_startButton->setToolTip(QStringLiteral("启动外部 pyOCD/OpenOCD，并在本机 GDB 端口监听"));
    m_stopButton = new QPushButton(QStringLiteral("停止 GDB Server"), serverGroup);
    m_stopButton->setObjectName(QStringLiteral("probe-stop"));
    m_stopButton->setToolTip(QStringLiteral("先 terminate，约 1.5 秒后仍未退出则 kill"));
    connect(m_startButton, &QPushButton::clicked, this, &ProbePane::onStartClicked);
    connect(m_stopButton, &QPushButton::clicked, this, &ProbePane::onStopClicked);

    m_statusLabel = new QLabel(QStringLiteral("空闲"), serverGroup);
    m_statusLabel->setObjectName(QStringLiteral("probe-status"));
    m_statusLabel->setMinimumWidth(230);
    m_messageLabel = new QLabel(serverGroup);
    m_messageLabel->setObjectName(QStringLiteral("probe-message"));
    m_messageLabel->setWordWrap(true);

    auto *buttonRow = new QHBoxLayout();
    buttonRow->addWidget(m_startButton);
    buttonRow->addWidget(m_stopButton);
    buttonRow->addSpacing(16);
    buttonRow->addWidget(m_statusLabel);
    buttonRow->addStretch(1);

    auto *serverLayout = new QVBoxLayout(serverGroup);
    serverLayout->addLayout(form);
    serverLayout->addLayout(buttonRow);
    serverLayout->addWidget(m_messageLabel);

    m_hintLabel = new QLabel(QString::fromUtf8(HintText), this);
    m_hintLabel->setObjectName(QStringLiteral("probe-hint"));
    m_hintLabel->setWordWrap(true);
    m_hintLabel->setStyleSheet(QStringLiteral("QLabel { color: #57606a; }"));

    // -- flash / verify -------------------------------------------------------
    auto *flashGroup = new QGroupBox(QStringLiteral("烧录 / 校验"), this);
    auto *flashForm = new QFormLayout(flashGroup);
    m_imageEdit = new QLineEdit(flashGroup);
    m_imageEdit->setObjectName(QStringLiteral("probe-image"));
    m_imageEdit->setPlaceholderText(QStringLiteral("选择 .bin / .hex / .elf"));
    m_browseImageButton = new QPushButton(QStringLiteral("浏览…"), flashGroup);
    m_browseImageButton->setObjectName(QStringLiteral("probe-browse-image"));
    connect(m_browseImageButton, &QPushButton::clicked, this,
            &ProbePane::onBrowseImageClicked);
    auto *imageRow = new QHBoxLayout();
    imageRow->addWidget(m_imageEdit, 1);
    imageRow->addWidget(m_browseImageButton);
    flashForm->addRow(QStringLiteral("镜像"), imageRow);

    m_flashButton = new QPushButton(QStringLiteral("烧录/校验"), flashGroup);
    m_flashButton->setObjectName(QStringLiteral("probe-flash"));
    m_flashButton->setToolTip(QStringLiteral("会先弹出确认框，点名后端、目标和镜像"));
    connect(m_flashButton, &QPushButton::clicked, this, &ProbePane::onFlashClicked);
    flashForm->addRow(m_flashButton);

    // -- log ------------------------------------------------------------------
    auto *logGroup = new QGroupBox(QStringLiteral("日志"), this);
    m_logPathLabel = new QLabel(QStringLiteral("日志：尚未创建（首次启动或烧录时写入 "
                                               "<workspace>/sessions/probe_<时间戳>/）"),
                                logGroup);
    m_logPathLabel->setObjectName(QStringLiteral("probe-log-path"));
    m_logPathLabel->setWordWrap(true);
    m_logPathLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_log = new QPlainTextEdit(logGroup);
    m_log->setObjectName(QStringLiteral("probe-log"));
    m_log->setReadOnly(true);
    m_log->setMaximumBlockCount(LogBlockLimit);
    m_log->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    auto *logLayout = new QVBoxLayout(logGroup);
    logLayout->addWidget(m_logPathLabel);
    logLayout->addWidget(m_log, 1);

    m_errorLabel = styledLabel(QString(), QString::fromLatin1(ErrorColor));
    m_errorLabel->setObjectName(QStringLiteral("probe-error"));
    m_errorLabel->hide();
    m_noticeLabel = styledLabel(QString(), QString::fromLatin1(NoticeColor));
    m_noticeLabel->setObjectName(QStringLiteral("probe-notice"));
    m_noticeLabel->hide();

    layout->addWidget(serverGroup);
    layout->addWidget(m_hintLabel);
    layout->addWidget(flashGroup);
    layout->addWidget(logGroup, 1);
    layout->addWidget(m_errorLabel);
    layout->addWidget(m_noticeLabel);

    connect(m_backendCombo, &QComboBox::currentIndexChanged, this,
            [this](int) { onBackendChanged(); });
}

void ProbePane::loadSettings()
{
    if (m_settings == nullptr) {
        updateBackendRows();
        return;
    }
    const ProbeBackend backend = backendFromId(
        m_settings->stringValue(QStringLiteral("probe/backend"),
                                QStringLiteral("pyocd")));
    {
        const QSignalBlocker blocker(m_backendCombo);
        m_backendCombo->setCurrentIndex(backend == ProbeBackend::OpenOcd ? 1 : 0);
    }
    const QString executable = m_settings->stringValue(
        QStringLiteral("probe/executable"), defaultExecutable(backend));
    m_executableEdit->setText(executable.isEmpty() ? defaultExecutable(backend) : executable);
    m_targetEdit->setText(m_settings->stringValue(QStringLiteral("probe/target")));
    m_configEdit->setText(
        m_settings->stringValue(QStringLiteral("probe/openocdConfig")));
    const int port = m_settings->intValue(QStringLiteral("probe/gdbPort"), DefaultGdbPort);
    if (port >= 1 && port <= 65535) {
        m_portSpin->setValue(port);
    }
    m_imageEdit->setText(m_settings->stringValue(QStringLiteral("probe/image")));
    updateBackendRows();
}

ProbeBackend ProbePane::selectedBackend() const
{
    return static_cast<ProbeBackend>(m_backendCombo->currentData().toInt());
}

void ProbePane::updateBackendRows()
{
    const ProbeBackend backend = selectedBackend();
    m_targetRow->setVisible(backend == ProbeBackend::PyOcd);
    m_configRow->setVisible(backend == ProbeBackend::OpenOcd);
}

ProbeConfig ProbePane::configFromFields() const
{
    ProbeConfig config;
    config.backend = selectedBackend();
    config.executable = m_executableEdit->text().trimmed();
    config.target = m_targetEdit->text().trimmed();
    config.openocdConfig = m_configEdit->text().trimmed();
    config.gdbPort = m_portSpin->value();
    config.image = m_imageEdit->text().trimmed();
    return config;
}

ProbeSnapshot ProbePane::snapshot() const
{
    return m_snapshot;
}

void ProbePane::detachApi()
{
    m_api = nullptr;
    refreshControls();
}

void ProbePane::detachSettings()
{
    m_settings = nullptr;
}

void ProbePane::onBackendChanged()
{
    const ProbeBackend backend = selectedBackend();
    const ProbeBackend other = backend == ProbeBackend::PyOcd ? ProbeBackend::OpenOcd
                                                              : ProbeBackend::PyOcd;
    const QString current = m_executableEdit->text().trimmed();
    if (current.isEmpty() || current == defaultExecutable(other)
        || current == defaultExecutable(backend)) {
        m_executableEdit->setText(defaultExecutable(backend));
    }
    updateBackendRows();
    if (m_settings != nullptr) {
        try {
            m_settings->setValue(QStringLiteral("probe/backend"), backendId(backend));
        } catch (...) {
            setError(QStringLiteral("保存探针后端设置失败。"));
        }
    }
}

void ProbePane::onStartClicked()
{
    if (m_api == nullptr) {
        return;
    }
    const ProbeConfig config = configFromFields();
    try {
        persistConnection(config);
        m_api->startServer(config);
        clearError();
    } catch (const std::exception &error) {
        setError(QStringLiteral("启动 GDB Server 失败：%1")
                     .arg(QString::fromUtf8(error.what())));
    } catch (...) {
        setError(QStringLiteral("启动 GDB Server 失败：未知错误"));
    }
}

void ProbePane::onStopClicked()
{
    if (m_api == nullptr) {
        return;
    }
    try {
        m_api->stopServer();
        clearError();
    } catch (const std::exception &error) {
        setError(QStringLiteral("停止 GDB Server 失败：%1")
                     .arg(QString::fromUtf8(error.what())));
    } catch (...) {
        setError(QStringLiteral("停止 GDB Server 失败：未知错误"));
    }
}

void ProbePane::onFlashClicked()
{
    if (m_api == nullptr) {
        return;
    }
    const ProbeConfig config = configFromFields();
    const QString problem = validateFlashConfig(config);
    if (!problem.isEmpty()) {
        setError(problem);
        return;
    }

    const QMessageBox::StandardButton answer =
        QMessageBox::question(this, QStringLiteral("确认烧录/校验"),
                              confirmationText(config),
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (answer != QMessageBox::Yes) {
        showNotice(QStringLiteral("已取消烧录/校验。"));
        return;
    }

    try {
        persistFlash(config);
        persistConnection(config);
        m_api->flash(config);
        clearError();
    } catch (const std::exception &error) {
        setError(QStringLiteral("烧录/校验失败：%1").arg(QString::fromUtf8(error.what())));
    } catch (...) {
        setError(QStringLiteral("烧录/校验失败：未知错误"));
    }
}

void ProbePane::onBrowseImageClicked()
{
    if (!m_imagePicker) {
        return;
    }
    const QString path = m_imagePicker(this);
    if (path.isEmpty()) {
        return;
    }
    m_imageEdit->setText(path);
    if (m_settings != nullptr) {
        try {
            m_settings->setValue(QStringLiteral("probe/image"), path);
        } catch (...) {
            setError(QStringLiteral("保存镜像路径失败。"));
        }
    }
}

QString ProbePane::confirmationText(const ProbeConfig &config) const
{
    const QString targetLabel = config.backend == ProbeBackend::OpenOcd
                                    ? QStringLiteral("OpenOCD 配置")
                                    : QStringLiteral("目标/板型");
    return QStringLiteral("将通过 %1 烧录/校验镜像，这会擦写并校验目标 Flash。\n\n"
                          "%2：%3\n"
                          "镜像：%4\n"
                          "GDB 端口：%5\n\n"
                          "确认继续吗？")
        .arg(backendDisplayName(config.backend), targetLabel, configTargetText(config),
             config.image)
        .arg(config.gdbPort);
}

void ProbePane::applySnapshot(const ProbeSnapshot &snapshot)
{
    m_snapshot = snapshot;
    if (!snapshot.logDirectory.isEmpty()) {
        m_logPathLabel->setText(
            QStringLiteral("日志：%1（server.log / flash.log）").arg(snapshot.logDirectory));
        m_logPathLabel->setToolTip(snapshot.logDirectory);
    }
    if (snapshot.hasError && !snapshot.error.isEmpty()) {
        setError(snapshot.error);
    } else if (snapshot.state != ProbeState::Error) {
        clearError();
    }
    applyStatus();
    refreshControls();
}

void ProbePane::applyStatus()
{
    QString text;
    QString color;
    switch (m_snapshot.state) {
    case ProbeState::Idle:
        text = QStringLiteral("空闲");
        color = QStringLiteral("#6e7781");
        break;
    case ProbeState::ServerStarting:
        text = QStringLiteral("GDB Server 启动中…");
        color = QStringLiteral("#9a6700");
        break;
    case ProbeState::ServerRunning:
        text = QStringLiteral("GDB Server 运行中 · 端口 %1").arg(m_portSpin->value());
        color = QStringLiteral("#1a7f37");
        break;
    case ProbeState::ServerStopping:
        text = QStringLiteral("GDB Server 停止中…");
        color = QStringLiteral("#9a6700");
        break;
    case ProbeState::FlashRunning:
        text = QStringLiteral("烧录/校验中…");
        color = QStringLiteral("#0969da");
        break;
    case ProbeState::Error:
        text = QStringLiteral("出错");
        color = QStringLiteral("#cf222e");
        break;
    }
    m_statusLabel->setText(text);
    m_statusLabel->setStyleSheet(
        QStringLiteral("QLabel { color: %1; font-weight: bold; }").arg(color));
    m_messageLabel->setText(m_snapshot.lastMessage);
}

void ProbePane::refreshControls()
{
    const bool starting = m_snapshot.state == ProbeState::ServerStarting;
    const bool stopping = m_snapshot.state == ProbeState::ServerStopping;
    const bool serverBusy = m_snapshot.serverRunning || starting || stopping;
    const bool flashBusy = m_snapshot.flashRunning
                           || m_snapshot.state == ProbeState::FlashRunning;

    m_startButton->setEnabled(m_api != nullptr && !serverBusy && !flashBusy);
    m_stopButton->setEnabled(m_api != nullptr && (m_snapshot.serverRunning || starting)
                             && !stopping);
    m_flashButton->setEnabled(m_api != nullptr && !serverBusy && !flashBusy);
    m_flashButton->setToolTip(
        serverBusy ? QStringLiteral("请先停止 GDB Server 再烧录：同一个探针不能被两个进程同时占用")
                   : QStringLiteral("会先弹出确认框，点名后端、目标和镜像"));
}

void ProbePane::setError(const QString &message)
{
    m_errorLabel->setText(message);
    m_errorLabel->show();
}

void ProbePane::clearError()
{
    m_errorLabel->clear();
    m_errorLabel->hide();
}

void ProbePane::showNotice(const QString &message)
{
    m_noticeLabel->setText(message);
    m_noticeLabel->show();
    QTimer::singleShot(NoticeMs, this, [this] {
        if (m_noticeLabel != nullptr) {
            m_noticeLabel->clear();
            m_noticeLabel->hide();
        }
    });
}

void ProbePane::applyLog(const ProbeLogEvent &event)
{
    appendLogLine(event.timestampNs, event.level, event.message);
}

void ProbePane::appendLogLine(qint64 timestampNs, const QString &level, const QString &message)
{
    m_log->appendPlainText(QStringLiteral("[%1] [%2] %3")
                               .arg(timestampText(timestampNs), levelText(level), message));
}

void ProbePane::showOverflow(int dropped)
{
    appendLogLine(QDateTime::currentMSecsSinceEpoch() * 1000000LL, QStringLiteral("warning"),
                  QStringLiteral("界面日志已丢弃 %1 条较早记录；完整日志见上方路径。")
                      .arg(dropped));
}

void ProbePane::persistConnection(const ProbeConfig &config)
{
    if (m_settings == nullptr) {
        return;
    }
    m_settings->setValue(QStringLiteral("probe/backend"), backendId(config.backend));
    m_settings->setValue(QStringLiteral("probe/executable"), config.executable);
    m_settings->setValue(QStringLiteral("probe/target"), config.target);
    m_settings->setValue(QStringLiteral("probe/openocdConfig"), config.openocdConfig);
    m_settings->setValue(QStringLiteral("probe/gdbPort"), config.gdbPort);
}

void ProbePane::persistFlash(const ProbeConfig &config)
{
    if (m_settings == nullptr) {
        return;
    }
    m_settings->setValue(QStringLiteral("probe/image"), config.image);
}

} // namespace egt::probe
