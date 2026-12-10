#include "tools/hci/application/HciTypes.h"

#include "tools/hci/application/HciMessages.h"

#include <QRegularExpression>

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
    if (filter.searchMode == HciSearchMode::Regex && !text.isEmpty()) {
        const QRegularExpression expression(text);
        if (!expression.isValid()) {
            if (error != nullptr) {
                *error = QStringLiteral("正则表达式无效：%1").arg(expression.errorString());
            }
            return false;
        }
    }
    if (filter.searchMode == HciSearchMode::Hex && !text.isEmpty()) {
        QString compact = text;
        compact.remove(QRegularExpression(QStringLiteral("\\s+")));
        compact.remove(QRegularExpression(QStringLiteral("0[xX]")));
        if (compact.size() % 2 != 0
            || compact.contains(QRegularExpression(QStringLiteral("[^0-9A-Fa-f]")))) {
            if (error != nullptr) {
                *error = QStringLiteral("HEX 搜索需要偶数个十六进制字符");
            }
            return false;
        }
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
