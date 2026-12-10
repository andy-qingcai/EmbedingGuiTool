#include "tools/firmware/infrastructure/file_reader.h"

#include "tools/firmware/application/messages.h"

#include <QFile>
#include <QFileInfo>

#include <stdexcept>

namespace egt::firmware {

FirmwareFileReader::FirmwareFileReader(qint64 maxBytes)
    : m_maxBytes(maxBytes)
{
    if (m_maxBytes <= 0) {
        throw std::invalid_argument("max bytes must be positive");
    }
}

QByteArray FirmwareFileReader::read(const QString &path)
{
    if (path.trimmed().isEmpty()) {
        throw FileReadError(messages::pathEmpty());
    }
    // An embedded NUL makes the path invalid before the OS sees it.
    if (path.contains(QChar(u'\0'))) {
        throw FileReadError(QStringLiteral("路径无效，无法读取：\"%1\"").arg(path));
    }

    const QFileInfo info(path);
    if (!info.exists()) {
        throw FileReadError(QStringLiteral("文件不存在：%1").arg(path));
    }
    if (info.isDir()) {
        throw FileReadError(QStringLiteral("这是一个目录，不是文件：%1").arg(path));
    }
    if (!info.isReadable()) {
        throw FileReadError(QStringLiteral("没有权限读取：%1").arg(path));
    }
    if (!info.isFile()) {
        throw FileReadError(QStringLiteral("不是普通文件：%1").arg(path));
    }
    if (info.size() > m_maxBytes) {
        throw FileReadError(QStringLiteral("文件过大：%1（%2 字节，上限 %3 字节）")
                                .arg(path)
                                .arg(info.size())
                                .arg(m_maxBytes));
    }

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (file.error() == QFileDevice::PermissionsError) {
            throw FileReadError(QStringLiteral("没有权限读取：%1").arg(path));
        }
        throw FileReadError(
            QStringLiteral("无法读取文件 %1：%2").arg(path, file.errorString()));
    }
    const QByteArray data = file.readAll();
    if (file.error() != QFileDevice::NoError) {
        if (file.error() == QFileDevice::PermissionsError) {
            throw FileReadError(QStringLiteral("没有权限读取：%1").arg(path));
        }
        throw FileReadError(
            QStringLiteral("无法读取文件 %1：%2").arg(path, file.errorString()));
    }
    if (data.size() > m_maxBytes) {
        // The file grew between stat() and read(); the limit still holds.
        throw FileReadError(QStringLiteral("文件过大：%1（%2 字节，上限 %3 字节）")
                                .arg(path)
                                .arg(data.size())
                                .arg(m_maxBytes));
    }
    return data;
}

} // namespace egt::firmware
