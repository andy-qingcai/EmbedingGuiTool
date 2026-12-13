#pragma once

#include "tools/qlog/domain/QlogFieldDecoder.h"
#include "tools/qlog/domain/QlogProtocol.h"

#include <QString>
#include <QVector>

#include <optional>

namespace egt::qlog {

/// "HH:MM:SS.mmm" from a millisecond counter (hours may exceed 99).
QString formatTimestamp(quint64 milliseconds);

/// Render one line without the severity/timestamp decoration:
/// printf(formatText, values). A conversion with no value renders as
/// `<missing>`; `%p` becomes `0x` + `2 * ptrBytes` hex digits; `%%` is a
/// literal percent and a trailing lone `%` stays a literal percent.
QString formatMessage(const QString &formatText, const QVector<Value> &values,
                      const ProtocolConfig &config);

/// `[HH:MM:SS.mmm] SEV message` when a timestamp is present, otherwise
/// `SEV message`.
QString formatRecord(Severity severity, const QString &formatText,
                     const QVector<Value> &values, std::optional<quint64> timestamp,
                     const ProtocolConfig &config);

} // namespace egt::qlog
