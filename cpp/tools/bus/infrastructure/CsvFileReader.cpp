#include "tools/bus/infrastructure/CsvFileReader.h"

#include "tools/bus/application/Messages.h"

#include <QFile>
#include <QFileInfo>

#include <algorithm>

namespace egt::bus {

CsvFileReader::CsvFileReader(qint64 maxBytes) : m_maxBytes(std::max<qint64>(maxBytes, 1)) {}

QByteArray CsvFileReader::read(const QString &path)
{
    const QFileInfo info(path);
    if (!info.exists()) {
        throw BusFileError(messages::fileNotFound(path));
    }
    if (!info.isFile()) {
        throw BusFileError(messages::notAFile(path));
    }
    const qint64 size = info.size();
    if (size < 0) {
        throw BusFileError(messages::fileUnreadable(path));
    }
    if (size > m_maxBytes) {
        throw BusFileError(messages::fileTooLarge(path, size, m_maxBytes));
    }

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        throw BusFileError(messages::fileUnreadable(path));
    }
    const QByteArray data = file.read(m_maxBytes + 1);
    if (file.error() != QFileDevice::NoError) {
        throw BusFileError(messages::fileUnreadable(path));
    }
    if (data.size() > m_maxBytes) { // grew between stat and read
        throw BusFileError(messages::fileTooLarge(path, data.size(), m_maxBytes));
    }
    return data;
}

} // namespace egt::bus
