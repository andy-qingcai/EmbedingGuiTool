#include "tools/autotest/presentation/OpenSerialDialog.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

namespace egt::autotest {

OpenSerialDialog::OpenSerialDialog(QWidget *parent) : QDialog(parent)
{
    setWindowTitle(QStringLiteral("打开串口（产测自动化）"));
    resize(520, 240);

    endpointEdit = new QLineEdit(this);
    endpointEdit->setPlaceholderText(
        QStringLiteral("COM3 / /dev/cu.usbserial-1420 / sim://echo"));
    baudCombo = new QComboBox(this);
    baudCombo->setEditable(true);
    for (const int baud :
         {9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600}) {
        baudCombo->addItem(QString::number(baud));
    }
    baudCombo->setCurrentText(QStringLiteral("115200"));
    labelEdit = new QLineEdit(this);
    labelEdit->setPlaceholderText(QStringLiteral("可选：会话列表里显示的名字"));

    auto *form = new QFormLayout();
    form->addRow(QStringLiteral("端点"), endpointEdit);
    form->addRow(QStringLiteral("波特率"), baudCombo);
    form->addRow(QStringLiteral("名称"), labelEdit);

    warningLabel = new QLabel(
        QStringLiteral("打开串口会翻转 DTR / RTS，可能复位 Arduino / ESP32 这类板子。"
                       "会话默认落盘到 sessions/serial_<时间戳>/。"),
        this);
    warningLabel->setWordWrap(true);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("打开"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
    connect(buttons, &QDialogButtonBox::accepted, this, &OpenSerialDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &OpenSerialDialog::reject);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(warningLabel);
    layout->addStretch(1);
    layout->addWidget(buttons);
}

QString OpenSerialDialog::endpoint() const
{
    return endpointEdit->text().trimmed();
}

int OpenSerialDialog::baudrate() const
{
    bool ok = false;
    const int value = baudCombo->currentText().trimmed().toInt(&ok);
    return ok && value > 0 ? value : 115200;
}

QString OpenSerialDialog::label() const
{
    return labelEdit->text().trimmed();
}

} // namespace egt::autotest
