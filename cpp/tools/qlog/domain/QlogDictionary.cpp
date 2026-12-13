#include "tools/qlog/domain/QlogDictionary.h"

#include <algorithm>

namespace egt::qlog {

void Dictionary::insert(quint32 stringId, const QString &text)
{
    m_texts.insert(stringId, text);
}

void Dictionary::insertIfAbsent(quint32 stringId, const QString &text)
{
    if (!m_texts.contains(stringId)) {
        m_texts.insert(stringId, text);
    }
}

bool Dictionary::contains(quint32 stringId) const
{
    return m_texts.contains(stringId);
}

std::optional<QString> Dictionary::textFor(quint32 stringId) const
{
    const auto it = m_texts.constFind(stringId);
    if (it == m_texts.constEnd()) {
        return std::nullopt;
    }
    return it.value();
}

QList<quint32> Dictionary::ids() const
{
    QList<quint32> result = m_texts.keys();
    std::sort(result.begin(), result.end());
    return result;
}

QString unknownIdText(quint32 stringId)
{
    return QStringLiteral("<unknown id=0x%1>").arg(stringId, 8, 16, QLatin1Char('0'));
}

} // namespace egt::qlog
