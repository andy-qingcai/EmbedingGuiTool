#include "tools/fwmerge/infrastructure/file_store.h"

#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

#include <stdexcept>

namespace egt::fwmerge {

FileImageStore::FileImageStore(qint64 maxFileBytes)
    : m_maxFileBytes(maxFileBytes)
{
    if (m_maxFileBytes <= 0) {
        throw std::invalid_argument("max file bytes must be positive");
    }
}

QByteArray FileImageStore::read(const QString &path)
{
    if (path.trimmed().isEmpty()) {
        throw FileStoreError(QStringLiteral("文件路径为空"));
    }
    if (path.contains(QChar(u'\0'))) {
        throw FileStoreError(QStringLiteral("路径无效，无法读取：\"%1\"").arg(path));
    }

    const QFileInfo info(path);
    if (!info.exists()) {
        throw FileStoreError(QStringLiteral("文件不存在：%1").arg(path));
    }
    if (info.isDir()) {
        throw FileStoreError(QStringLiteral("这是一个目录，不是文件：%1").arg(path));
    }
    if (!info.isReadable()) {
        throw FileStoreError(QStringLiteral("没有权限读取：%1").arg(path));
    }
    if (!info.isFile()) {
        throw FileStoreError(QStringLiteral("不是普通文件：%1").arg(path));
    }
    if (info.size() > m_maxFileBytes) {
        throw FileStoreError(QStringLiteral("文件过大：%1（%2 字节，上限 %3 字节）")
                                 .arg(path)
                                 .arg(info.size())
                                 .arg(m_maxFileBytes));
    }

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        throw FileStoreError(
            QStringLiteral("无法读取文件 %1：%2").arg(path, file.errorString()));
    }
    const QByteArray data = file.readAll();
    if (file.error() != QFileDevice::NoError) {
        throw FileStoreError(
            QStringLiteral("无法读取文件 %1：%2").arg(path, file.errorString()));
    }
    if (data.size() > m_maxFileBytes) {
        // The file grew between stat() and read(); the limit still holds.
        throw FileStoreError(QStringLiteral("文件过大：%1（%2 字节，上限 %3 字节）")
                                 .arg(path)
                                 .arg(data.size())
                                 .arg(m_maxFileBytes));
    }
    return data;
}

void FileImageStore::write(const QString &path, const QByteArray &bytes)
{
    if (path.trimmed().isEmpty()) {
        throw FileStoreError(QStringLiteral("文件路径为空"));
    }
    if (path.contains(QChar(u'\0'))) {
        throw FileStoreError(QStringLiteral("路径无效，无法写入：\"%1\"").arg(path));
    }
    const QFileInfo info(path);
    if (info.exists() && info.isDir()) {
        throw FileStoreError(QStringLiteral("这是一个目录，不是文件：%1").arg(path));
    }
    if (bytes.size() > m_maxFileBytes) {
        throw FileStoreError(QStringLiteral("导出内容过大：%1 字节（上限 %2 字节）")
                                 .arg(bytes.size())
                                 .arg(m_maxFileBytes));
    }

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        throw FileStoreError(
            QStringLiteral("无法写入文件 %1：%2").arg(path, file.errorString()));
    }
    if (file.write(bytes) != bytes.size()) {
        const QString detail = file.errorString();
        file.cancelWriting();
        throw FileStoreError(QStringLiteral("写入文件 %1 失败：%2").arg(path, detail));
    }
    if (!file.commit()) {
        throw FileStoreError(
            QStringLiteral("保存文件 %1 失败：%2").arg(path, file.errorString()));
    }
}

} // namespace egt::fwmerge
