#include "tools/qlog/infrastructure/DictionaryLoader.h"

#include "tools/qlog/application/QlogMessages.h"
#include "tools/qlog/application/QlogTypes.h"
#include "tools/qlog/infrastructure/ElfDictionary.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QSaveFile>

#include <algorithm>

namespace egt::qlog {
namespace {

constexpr int kMaxDictionaryEntries = 1000000;

bool readWholeFile(const QString &path, qint64 limit, QByteArray *data, QString *error)
{
    const QFileInfo info(path);
    if (!info.exists()) {
        *error = messages::fileNotFound(path);
        return false;
    }
    if (!info.isFile()) {
        *error = messages::notAFile(path);
        return false;
    }
    if (info.size() > limit) {
        *error = messages::streamTooLarge(path, info.size(), limit);
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        *error = messages::streamUnreadable(path);
        return false;
    }
    *data = file.read(limit + 1);
    if (file.error() != QFileDevice::NoError) {
        *error = messages::streamUnreadable(path);
        return false;
    }
    if (data->size() > limit) {
        *error = messages::streamTooLarge(path, data->size(), limit);
        return false;
    }
    return true;
}

bool parseKey(const QString &key, quint32 *id)
{
    const QString trimmed = key.trimmed();
    bool ok = false;
    if (trimmed.startsWith(QLatin1String("0x"), Qt::CaseInsensitive)) {
        *id = trimmed.mid(2).toUInt(&ok, 16);
        return ok;
    }
    *id = trimmed.toUInt(&ok, 10);
    return ok;
}

} // namespace

QByteArray dictionaryToJson(const Dictionary &dictionary)
{
    QJsonObject object;
    const QList<quint32> ids = dictionary.ids();
    for (quint32 id : ids) {
        const std::optional<QString> text = dictionary.textFor(id);
        if (!text.has_value()) {
            continue;
        }
        object.insert(QStringLiteral("0x%1").arg(id, 8, 16, QLatin1Char('0')), *text);
    }
    QByteArray out = QJsonDocument(object).toJson(QJsonDocument::Indented);
    out.append('\n');
    return out;
}

bool dictionaryFromJson(const QByteArray &data, Dictionary *dictionary, QString *error)
{
    if (error != nullptr) {
        error->clear();
    }
    if (dictionary == nullptr) {
        if (error != nullptr) {
            *error = QStringLiteral("没有字典输出目标");
        }
        return false;
    }
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(data, &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        if (error != nullptr) {
            *error = QStringLiteral("JSON 解析失败（偏移 %1）：%2")
                         .arg(parseError.offset)
                         .arg(parseError.errorString());
        }
        return false;
    }
    if (!document.isObject()) {
        if (error != nullptr) {
            *error = QStringLiteral("JSON 顶层必须是对象");
        }
        return false;
    }
    const QJsonObject object = document.object();
    if (object.size() > kMaxDictionaryEntries) {
        if (error != nullptr) {
            *error = QStringLiteral("字典条目太多：%1（上限 %2）")
                         .arg(object.size())
                         .arg(kMaxDictionaryEntries);
        }
        return false;
    }
    Dictionary result;
    for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
        quint32 id = 0;
        if (!parseKey(it.key(), &id)) {
            if (error != nullptr) {
                *error = QStringLiteral("字典键不是有效地址：%1").arg(it.key());
            }
            return false;
        }
        if (!it.value().isString()) {
            if (error != nullptr) {
                *error = QStringLiteral("字典值必须是字符串：%1").arg(it.key());
            }
            return false;
        }
        result.insert(id, it.value().toString());
    }
    *dictionary = result;
    return true;
}

QlogDictionaryLoad DictionaryLoader::loadElf(const QString &path)
{
    QlogDictionaryLoad result;
    QByteArray data;
    QString error;
    if (!readWholeFile(path, kMaxElfBytes, &data, &error)) {
        result.error = error;
        return result;
    }
    ElfDictionaryResult parsed = loadElfDictionary(data);
    result.elfType = parsed.elfType;
    result.source = parsed.source;
    result.symbolCount = parsed.symbolCount;
    result.blindCount = parsed.blindCount;
    if (!parsed.ok) {
        result.error = messages::elfReadFailed(path, parsed.error);
        return result;
    }
    result.ok = true;
    result.dictionary = parsed.dictionary;
    return result;
}

QlogDictionaryLoad DictionaryLoader::loadJson(const QString &path)
{
    QlogDictionaryLoad result;
    QByteArray data;
    QString error;
    if (!readWholeFile(path, kMaxDictionaryJsonBytes, &data, &error)) {
        result.error = error;
        return result;
    }
    Dictionary dictionary;
    if (!dictionaryFromJson(data, &dictionary, &error)) {
        result.error = messages::dictionaryJsonInvalid(path, error);
        return result;
    }
    result.ok = true;
    result.source = QStringLiteral("json");
    result.symbolCount = dictionary.size();
    result.dictionary = dictionary;
    return result;
}

bool DictionaryLoader::saveJson(const QString &path, const Dictionary &dictionary,
                                QString *error)
{
    if (error != nullptr) {
        error->clear();
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error != nullptr) {
            *error = messages::dictionaryExportFailed(path);
        }
        return false;
    }
    file.write(dictionaryToJson(dictionary));
    if (!file.commit()) {
        if (error != nullptr) {
            *error = messages::dictionaryExportFailed(path);
        }
        return false;
    }
    return true;
}

} // namespace egt::qlog
