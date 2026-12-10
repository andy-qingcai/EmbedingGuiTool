#pragma once

#include <QString>

namespace egt::serial {

enum class Parity { None, Even, Odd, Mark, Space };
enum class FlowControl { None, XonXoff, RtsCts, DsrDtr };

inline constexpr int kMaxBaudRate = 20000000;

/// How to open one endpoint plus the text decoding used by the pipeline.
/// `validate()` is the only gate; a valid value can be passed around freely.
struct SerialConfig {
    QString endpoint;
    int baudRate = 115200;
    int dataBits = 8;
    Parity parity = Parity::None;
    double stopBits = 1.0;
    FlowControl flowControl = FlowControl::None;
    QString encoding = QStringLiteral("utf-8");
    QString label;

    QString scheme() const;
    bool isVirtual() const;
    QString endpointKey() const;
    QString displayName() const;
    QString describe() const;
};

bool validateSerialConfig(const SerialConfig &config, QString *error);
QString paritySymbol(Parity parity);

} // namespace egt::serial
