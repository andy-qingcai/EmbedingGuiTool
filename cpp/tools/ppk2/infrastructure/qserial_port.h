#pragma once

#include "tools/ppk2/application/ports.h"

#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>

namespace egt::ppk2::infrastructure {

/// A byte channel over one QSerialPort. The PPK2 CDC port ignores the baud rate
/// (9600 is the convention used by every PPK2 tool).
class QSerialPortBytePort : public application::SerialBytePort {
public:
    /// Opens the port; a failure raises BytePortError(OpenFailed/DeviceLost).
    QSerialPortBytePort(const QString &portName, double timeoutSeconds);
    ~QSerialPortBytePort() override;

    int write(const QByteArray &data) override;
    QByteArray read(int size) override;
    int inWaiting() const override;
    void resetInputBuffer() override;
    void close() override;
    void setTimeout(double seconds) override;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

/// SerialPortFactory over QSerialPort (production hardware path).
application::SerialPortFactory makeQSerialPortFactory();

/// Serial ports the discovery may open: the ones that look like a PPK2.
///
/// Deliberately narrower than "any usbmodem port": discovery opens every
/// candidate and toggles DTR, which resets unrelated boards. Only devices that
/// announce themselves as Nordic hardware are touched: a description naming the
/// PPK2, a Nordic manufacturer string, or Nordic's vendor id (0x1915).
QStringList ppk2CandidatePorts();

/// USB serial ports a scan will not open: (device, description), for manual choice.
QList<QPair<QString, QString>> otherUsbSerialPorts();

} // namespace egt::ppk2::infrastructure
