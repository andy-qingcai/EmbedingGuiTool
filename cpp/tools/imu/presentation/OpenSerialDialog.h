#pragma once

#include <QDialog>
#include <QString>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;

namespace egt::imu::presentation {

/// Collects the endpoint, baud rate and capture choice before opening a port.
///
/// Opening a port flips DTR/RTS and can reset the attached board, so the dialog
/// says so and only the explicit OK returns a request.
class OpenSerialDialog final : public QDialog {
    Q_OBJECT
public:
    explicit OpenSerialDialog(const QString &defaultBaud, QWidget *parent = nullptr);

    QString endpoint() const;
    int baudRate() const;
    bool capture() const;

    QLineEdit *endpointEdit = nullptr;
    QComboBox *baudCombo = nullptr;
    QCheckBox *captureCheck = nullptr;
    QLabel *warningLabel = nullptr;
};

} // namespace egt::imu::presentation
