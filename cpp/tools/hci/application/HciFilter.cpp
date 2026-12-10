#include "tools/hci/application/HciTypes.h"

#include "tools/hci/application/HciMessages.h"

namespace egt::hci {
namespace {

const QSet<QString> &knownKinds()
{
    static const QSet<QString> kinds = {
        QStringLiteral("command"), QStringLiteral("event"), QStringLiteral("acl"),
        QStringLiteral("sco"),     QStringLiteral("iso"),   QStringLiteral("unknown"),
    };
    return kinds;
}

const QSet<QString> &knownDirections()
{
    static const QSet<QString> directions = {QStringLiteral("sent"),
                                             QStringLiteral("received")};
    return directions;
}

} // namespace

bool validateHciFilter(const HciFilter &filter, QString *error)
{
    const QString text = filter.text.trimmed();
    if (text.size() > kMaxFilterText) {
        if (error != nullptr) {
            *error = messages::filterTextTooLong(text.size(), kMaxFilterText);
        }
        return false;
    }
    for (const QString &kind : filter.kinds) {
        if (!knownKinds().contains(kind)) {
            if (error != nullptr) {
                *error = messages::filterKindUnknown(kind);
            }
            return false;
        }
    }
    for (const QString &direction : filter.directions) {
        if (!knownDirections().contains(direction)) {
            if (error != nullptr) {
                *error = messages::filterDirectionUnknown(direction);
            }
            return false;
        }
    }
    return true;
}

HciFilter trimmedHciFilter(const HciFilter &filter)
{
    HciFilter result = filter;
    result.text = filter.text.trimmed();
    return result;
}

} // namespace egt::hci
