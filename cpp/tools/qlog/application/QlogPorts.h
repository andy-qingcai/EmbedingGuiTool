#pragma once

#include "tools/qlog/domain/QlogDictionary.h"

#include <QByteArray>
#include <QString>

namespace egt::qlog {

struct QlogFileInfo {
    bool ok = false;
    qint64 size = 0;
    QString error;
};

struct QlogFileRead {
    bool ok = false;
    QByteArray data;
    QString error;
};

/// Outbound port: where a stream / ELF file comes from. The application layer
/// only reads through this interface; the adapter owns QFile.
class QlogFilePort {
public:
    virtual ~QlogFilePort() = default;

    /// The file's size. Fills `error` when unknown.
    virtual QlogFileInfo size(const QString &path) = 0;
    /// The whole file, refusing one larger than `maxBytes`.
    virtual QlogFileRead read(const QString &path, qint64 maxBytes) = 0;
};

struct QlogDictionaryLoad {
    bool ok = false;
    Dictionary dictionary;
    QString error;
    /// "symtab", "section", "json" or "none".
    QString source;
    QString elfType;
    int symbolCount = 0;
    int blindCount = 0;
};

/// Outbound port: build / persist the String ID dictionary.
class QlogDictionaryPort {
public:
    virtual ~QlogDictionaryPort() = default;

    /// Read an ELF image and extract its `qlog_s*` strings.
    virtual QlogDictionaryLoad loadElf(const QString &path) = 0;
    /// Load a previously exported `0x<id>` -> text JSON dictionary.
    virtual QlogDictionaryLoad loadJson(const QString &path) = 0;
    /// Write `0x<id>` -> text JSON (the Trice til.json pattern).
    virtual bool saveJson(const QString &path, const Dictionary &dictionary, QString *error) = 0;
};

} // namespace egt::qlog
