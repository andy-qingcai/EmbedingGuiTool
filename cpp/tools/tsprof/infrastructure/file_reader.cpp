#include "tools/tsprof/infrastructure/file_reader.h"

#include "tools/tsprof/application/messages.h"

#include <QFile>
#include <QFileInfo>

#include <algorithm>

namespace egt::tsprof {

TsprofFileReader::TsprofFileReader(qint64 maxBytes)
    : m_maxBytes(std::max<qint64>(maxBytes, 1))
{
}

QByteArray TsprofFileReader::read(const QString &path)
{
    const QFileInfo info(path);
    if (!info.exists()) {
        throw FileReadError(messages::fileNotFound(path));
    }
    if (!info.isFile()) {
        throw FileReadError(messages::notAFile(path));
    }
    const qint64 size = info.size();
    if (size < 0) {
        throw FileReadError(messages::fileUnreadable(path));
    }
    if (size > m_maxBytes) {
        throw FileReadError(messages::fileTooLarge(path, size, m_maxBytes));
    }

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        throw FileReadError(messages::fileUnreadable(path));
    }
    const QByteArray data = file.read(m_maxBytes + 1);
    if (file.error() != QFileDevice::NoError) {
        throw FileReadError(messages::fileUnreadable(path));
    }
    if (data.size() > m_maxBytes) { // it grew between the stat and the read
        throw FileReadError(messages::fileTooLarge(path, data.size(), m_maxBytes));
    }
    return data;
}

} // namespace egt::tsprof
