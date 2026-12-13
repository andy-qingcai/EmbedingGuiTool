#include "tools/qlog/infrastructure/FileSource.h"

#include "tools/qlog/application/QlogMessages.h"

#include <QFile>
#include <QFileInfo>

#include <algorithm>

namespace egt::qlog {

QlogFileInfo FileSource::size(const QString &path)
{
    QlogFileInfo result;
    const QFileInfo info(path);
    if (!info.exists()) {
        result.error = messages::fileNotFound(path);
        return result;
    }
    if (!info.isFile()) {
        result.error = messages::notAFile(path);
        return result;
    }
    const qint64 size = info.size();
    if (size < 0) {
        result.error = messages::streamUnreadable(path);
        return result;
    }
    result.ok = true;
    result.size = size;
    return result;
}

QlogFileRead FileSource::read(const QString &path, qint64 maxBytes)
{
    QlogFileRead result;
    const qint64 limit = std::max<qint64>(maxBytes, 1);
    const QlogFileInfo sizeResult = size(path);
    if (!sizeResult.ok) {
        result.error = sizeResult.error;
        return result;
    }
    if (sizeResult.size > limit) {
        result.error = messages::streamTooLarge(path, sizeResult.size, limit);
        return result;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        result.error = messages::streamUnreadable(path);
        return result;
    }
    const QByteArray data = file.read(limit + 1);
    if (file.error() != QFileDevice::NoError) {
        result.error = messages::streamUnreadable(path);
        return result;
    }
    if (data.size() > limit) { // it grew between the stat and the read
        result.error = messages::streamTooLarge(path, data.size(), limit);
        return result;
    }
    result.ok = true;
    result.data = data;
    return result;
}

} // namespace egt::qlog
