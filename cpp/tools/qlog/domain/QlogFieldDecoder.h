#pragma once

#include "tools/qlog/domain/QlogProtocol.h"

#include <QByteArray>
#include <QString>
#include <QVector>

#include <stdexcept>

namespace egt::qlog {

/// One decoded argument. The active member follows `type`; `unsignedValue` is
/// also the display value of a pointer and of `%c`.
struct Value {
    FieldType type = FieldType::I32;
    qint64 signedValue = 0;
    quint64 unsignedValue = 0;
    double realValue = 0.0;
    QString text;
};

/// ARGS bytes do not match the type sequence derived from the format text
/// (too short, too long, or a truncated `%s`).
class PayloadMismatch : public std::runtime_error {
public:
    explicit PayloadMismatch(const QString &message);
    QString message() const { return QString::fromUtf8(what()); }
};

/// Split the ARGS block according to the format text (wire format §4.2).
/// Throws PayloadMismatch when the bytes and the conversion sequence disagree.
QVector<Value> decodePayload(const QString &format, const QByteArray &args,
                             const ProtocolConfig &config);

} // namespace egt::qlog
