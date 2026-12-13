#include "tools/imu/presentation/OpenSerialDialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QVBoxLayout>

namespace egt::imu::presentation {

OpenSerialDialog::OpenSerialDialog(const QString &defaultBaud, QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(QStringLiteral("打开串口（AMSP IMU）"));
    auto *layout = new QVBoxLayout(this);

    warningLabel = new QLabel(
        QStringLiteral("打开串口会翻转 DTR/RTS，可能复位 Arduino / ESP32 这类板子。\n"
                       "AMSP 默认 460800 baud，8N1，无流控。原始字节会落盘到 sessions/。"),
        this);
    warningLabel->setWordWrap(true);
    layout->addWidget(warningLabel);

    auto *form = new QFormLayout();
    endpointEdit = new QLineEdit(this);
    endpointEdit->setPlaceholderText(QStringLiteral("/dev/cu.usbserial-… 或 COM3"));
    form->addRow(QStringLiteral("串口端点"), endpointEdit);

    baudCombo = new QComboBox(this);
    baudCombo->setEditable(true);
    for (int baud : {115200, 230400, 460800, 921600}) {
        baudCombo->addItem(QString::number(baud), baud);
    }
    const int index = baudCombo->findText(defaultBaud);
    if (index >= 0) {
        baudCombo->setCurrentIndex(index);
    } else {
        baudCombo->setCurrentText(defaultBaud);
    }
    form->addRow(QStringLiteral("波特率"), baudCombo);

    captureCheck = new QCheckBox(QStringLiteral("采集原始字节到 sessions/"), this);
    captureCheck->setChecked(true);
    form->addRow(QString(), captureCheck);
    layout->addLayout(form);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
}

QString OpenSerialDialog::endpoint() const
{
    return endpointEdit->text().trimmed();
}

int OpenSerialDialog::baudRate() const
{
    bool ok = false;
    const int typed = baudCombo->currentText().toInt(&ok);
    if (ok && typed > 0) {
        return typed;
    }
    return baudCombo->currentData().toInt();
}

bool OpenSerialDialog::capture() const
{
    return captureCheck->isChecked();
}

} // namespace egt::imu::presentation
