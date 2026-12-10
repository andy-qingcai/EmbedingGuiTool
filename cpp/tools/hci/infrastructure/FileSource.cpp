#include "tools/hci/infrastructure/FileSource.h"

#include "tools/hci/application/HciMessages.h"

#include <QFile>
#include <QFileInfo>

#include <algorithm>

namespace egt::hci {

HciFileSize FileSource::size(const QString &path)
{
    HciFileSize result;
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
        result.error = messages::fileUnreadable(path);
        return result;
    }
    result.ok = true;
    result.size = size;
    return result;
}

HciFileRead FileSource::read(const QString &path, qint64 maxBytes)
{
    HciFileRead result;
    const qint64 limit = std::max<qint64>(maxBytes, 1);
    // Before reading: a too large file is not read at all.
    const HciFileSize sizeResult = size(path);
    if (!sizeResult.ok) {
        result.error = sizeResult.error;
        return result;
    }
    if (sizeResult.size > limit) {
        result.error = messages::fileTooLarge(path, sizeResult.size, limit);
        return result;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        result.error = messages::fileUnreadable(path);
        return result;
    }
    const QByteArray data = file.read(limit + 1);
    if (file.error() != QFileDevice::NoError) {
        result.error = messages::fileUnreadable(path);
        return result;
    }
    if (data.size() > limit) { // it grew between the stat and the read
        result.error = messages::fileTooLarge(path, data.size(), limit);
        return result;
    }
    result.ok = true;
    result.data = data;
    return result;
}

} // namespace egt::hci
