#pragma once

#include <QString>

namespace egt::autotest::messages {

QString noSource();
QString sourceNotOpen(const QString &label);
QString alreadyRunning();
QString notRunning();
QString openFailed(const QString &endpoint, const QString &reason);
QString closeFailed(const QString &reason);
QString sendFailed(const QString &step, const QString &reason);
QString reportFailed(const QString &reason);
QString responseTooLarge(const QString &step);
QString finished(int passed, int failed, int skipped);
QString stopped(int passed, int failed, int skipped);

} // namespace egt::autotest::messages
