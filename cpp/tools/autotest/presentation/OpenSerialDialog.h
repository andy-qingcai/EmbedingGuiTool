#pragma once

#include <QDialog>
#include <QString>

class QComboBox;
class QLabel;
class QLineEdit;

namespace egt::autotest {

/// Collects an endpoint, a baud rate and an optional label for
/// `AutotestApi::openSerial`. Opening a port flips DTR/RTS, so the dialog says
/// so before the user confirms.
class OpenSerialDialog final : public QDialog {
    Q_OBJECT
public:
    explicit OpenSerialDialog(QWidget *parent = nullptr);

    QString endpoint() const;
    int baudrate() const;
    QString label() const;

    QLineEdit *endpointEdit = nullptr;
    QComboBox *baudCombo = nullptr;
    QLineEdit *labelEdit = nullptr;
    QLabel *warningLabel = nullptr;
};

} // namespace egt::autotest
