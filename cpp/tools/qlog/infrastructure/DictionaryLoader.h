#pragma once

#include "tools/qlog/application/QlogPorts.h"

#include <QByteArray>
#include <QString>

namespace egt::qlog {

/// Serialize a dictionary as a JSON object keyed by `"0x%08x"`, sorted by ID.
QByteArray dictionaryToJson(const Dictionary &dictionary);

/// Parse such an object. Keys may be `"0x..."` strings or plain numbers; every
/// value must be a string. Returns false with a sentence on bad JSON.
bool dictionaryFromJson(const QByteArray &data, Dictionary *dictionary, QString *error);

/// ELF + JSON dictionary adapter (the only place QFile / QJson touch the
/// dictionary).
class DictionaryLoader : public QlogDictionaryPort {
public:
    QlogDictionaryLoad loadElf(const QString &path) override;
    QlogDictionaryLoad loadJson(const QString &path) override;
    bool saveJson(const QString &path, const Dictionary &dictionary, QString *error) override;
};

} // namespace egt::qlog
