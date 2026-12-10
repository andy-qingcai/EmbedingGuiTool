#pragma once

#include <QWidget>

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;

namespace egt::crc {

class CrcPane : public QWidget {
    Q_OBJECT
public:
    explicit CrcPane(QWidget *parent = nullptr);

private slots:
    void compute();

private:
    QComboBox *m_modelCombo = nullptr;
    QLineEdit *m_input = nullptr;
    QPushButton *m_computeButton = nullptr;
    QLabel *m_result = nullptr;
};

} // namespace egt::crc
