#include "tools/crc/presentation/CrcPane.h"

#include "tools/crc/domain/Crc.h"

#include <QClipboard>
#include <QComboBox>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QVBoxLayout>

namespace egt::crc {

CrcPane::CrcPane(QWidget *parent) : QWidget(parent)
{
    m_modelCombo = new QComboBox(this);
    for (const CrcModel &model : catalog()) {
        m_modelCombo->addItem(model.name);
    }
    m_input = new QLineEdit(this);
    m_input->setPlaceholderText(QStringLiteral("输入 HEX，例如 01 03 00 00"));
    m_computeButton = new QPushButton(QStringLiteral("计算"), this);
    m_result = new QLabel(QStringLiteral("—"), this);
    m_result->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_result->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *copyButton = new QPushButton(QStringLiteral("复制"), this);

    auto *row = new QHBoxLayout();
    row->addWidget(new QLabel(QStringLiteral("模型"), this));
    row->addWidget(m_modelCombo);
    row->addWidget(m_input, 1);
    row->addWidget(m_computeButton);

    auto *resultRow = new QHBoxLayout();
    resultRow->addWidget(new QLabel(QStringLiteral("结果"), this));
    resultRow->addWidget(m_result, 1);
    resultRow->addWidget(copyButton);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(row);
    layout->addLayout(resultRow);
    layout->addStretch(1);

    connect(m_computeButton, &QPushButton::clicked, this, &CrcPane::compute);
    connect(m_input, &QLineEdit::returnPressed, this, &CrcPane::compute);
    connect(copyButton, &QPushButton::clicked, this, [this]() {
        QGuiApplication::clipboard()->setText(m_result->text());
    });
}

void CrcPane::compute()
{
    QString compact = m_input->text();
    compact.remove(QRegularExpression(QStringLiteral("\\s+")));
    compact.remove(QRegularExpression(QStringLiteral("0[xX]")));
    if (compact.size() % 2 != 0
        || compact.contains(QRegularExpression(QStringLiteral("[^0-9A-Fa-f]")))) {
        m_result->setText(QStringLiteral("HEX 格式错误：需要偶数个十六进制字符"));
        return;
    }
    CrcModel model;
    if (!findModel(m_modelCombo->currentText(), &model)) {
        m_result->setText(QStringLiteral("未知模型"));
        return;
    }
    const QByteArray data = QByteArray::fromHex(compact.toLatin1());
    m_result->setText(egt::crc::formatResult(egt::crc::compute(model, data), model.width));
}

} // namespace egt::crc
