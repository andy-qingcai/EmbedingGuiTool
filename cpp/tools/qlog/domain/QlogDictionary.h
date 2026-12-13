#pragma once

#include <QHash>
#include <QList>
#include <QString>

#include <optional>

namespace egt::qlog {

/// Immutable-by-convention String ID -> log string aggregate. The ELF (or a
/// JSON file) is read by the infrastructure layer and handed in; the domain
/// never touches files.
class Dictionary {
public:
    void insert(quint32 stringId, const QString &text);
    /// Keep the first text for an address (merged literals are harmless).
    void insertIfAbsent(quint32 stringId, const QString &text);

    bool contains(quint32 stringId) const;
    /// The format text, or std::nullopt when the ID is not in the dictionary.
    std::optional<QString> textFor(quint32 stringId) const;

    int size() const { return int(m_texts.size()); }
    bool isEmpty() const { return m_texts.isEmpty(); }
    void clear() { m_texts.clear(); }

    /// Ascending IDs, for a stable JSON export.
    QList<quint32> ids() const;
    const QHash<quint32, QString> &texts() const { return m_texts; }

private:
    QHash<quint32, QString> m_texts;
};

/// Fallback template used when an ID is missing from the dictionary.
QString unknownIdText(quint32 stringId);

} // namespace egt::qlog
