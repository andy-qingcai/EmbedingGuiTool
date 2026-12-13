#include "tools/qlog/application/QlogTypes.h"

#include "tools/qlog/application/QlogMessages.h"

#include <algorithm>

namespace egt::qlog {

bool validateQlogFilter(const QlogFilter &filter, QString *error)
{
    if (error != nullptr) {
        error->clear();
    }
    const QString text = filter.text.trimmed();
    if (text.size() > kMaxFilterText) {
        if (error != nullptr) {
            *error = messages::filterTextTooLong(text.size(), kMaxFilterText);
        }
        return false;
    }
    QList<int> severities = filter.severities.values();
    std::sort(severities.begin(), severities.end());
    for (int severity : severities) {
        if (severity < 0 || severity >= kSeverityCount) {
            if (error != nullptr) {
                *error = messages::filterSeverityUnknown(severity);
            }
            return false;
        }
    }
    return true;
}

QlogFilter trimmedQlogFilter(const QlogFilter &filter)
{
    QlogFilter result = filter;
    result.text = filter.text.trimmed();
    return result;
}

} // namespace egt::qlog
