#pragma once

#include "tools/autotest/domain/Plan.h"

#include <QByteArray>
#include <QHash>
#include <QString>

#include <optional>

namespace egt::autotest {

/// One variable: display text, raw bytes (when the source had bytes), number.
struct SavedValue {
    QString text;
    std::optional<QByteArray> raw;
    std::optional<double> number;
};

/// Apply `save` to the reply; throws ValueFormatError on a bad slice/match.
SavedValue extractValue(const SaveSpec &save, const QByteArray &received,
                        const QString &encoding);

/// Replace {{name}} placeholders with the variable's text; missing is an error.
QString substituteText(const QString &text, const QHash<QString, SavedValue> &variables);

/// Replace {{name}} placeholders with the variable's raw bytes as hex.
QString substituteHex(const QString &text, const QHash<QString, SavedValue> &variables);

/// Parse a (already substituted) hex send template into bytes.
QByteArray parseHexTemplate(const QString &text);

/// Throw ValueFormatError when the saved number violates the check.
void checkAssertions(const SaveSpec &save, const SavedValue &value,
                     const std::optional<double> &minimum,
                     const std::optional<double> &maximum,
                     const std::optional<double> &equals);

/// Evaluate a plan condition; a missing variable is an error, not a silent false.
bool conditionHolds(const Condition &condition, const QHash<QString, SavedValue> &variables);

} // namespace egt::autotest
