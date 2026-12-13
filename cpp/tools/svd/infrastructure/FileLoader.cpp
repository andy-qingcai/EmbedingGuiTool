#include "tools/svd/infrastructure/FileLoader.h"

#include <QFile>
#include <QFileInfo>

namespace egt::svd {

SvdFileError::SvdFileError(QString message) : m_message(std::move(message)) {}

const char *SvdFileError::what() const noexcept
{
    try {
        m_utf8 = m_message.toUtf8();
        return m_utf8.constData();
    } catch (...) {
        return "SVD file error";
    }
}

QByteArray SvdFileLoader::read(const QString &path)
{
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty()) {
        throw SvdFileError(QStringLiteral("SVD 文件路径不能为空"));
    }

    const QFileInfo info(trimmed);
    if (!info.exists()) {
        throw SvdFileError(QStringLiteral("SVD 文件不存在：%1").arg(trimmed));
    }
    if (!info.isFile()) {
        throw SvdFileError(QStringLiteral("路径不是文件：%1").arg(trimmed));
    }
    if (info.size() > kMaxSvdFileBytes) {
        throw SvdFileError(
            QStringLiteral("SVD 文件过大：%1（%2 MiB），上限为 %3 MiB")
                .arg(trimmed)
                .arg(info.size() / (1024.0 * 1024.0), 0, 'f', 1)
                .arg(kMaxSvdFileBytes / (1024 * 1024)));
    }

    QFile file(trimmed);
    if (!file.open(QIODevice::ReadOnly)) {
        throw SvdFileError(QStringLiteral("无法打开 SVD 文件：%1（%2）")
                               .arg(trimmed, file.errorString()));
    }
    const QByteArray data = file.readAll();
    if (file.error() != QFileDevice::NoError) {
        throw SvdFileError(QStringLiteral("读取 SVD 文件失败：%1（%2）")
                               .arg(trimmed, file.errorString()));
    }
    if (data.isEmpty()) {
        throw SvdFileError(QStringLiteral("SVD 文件为空：%1").arg(trimmed));
    }
    return data;
}

} // namespace egt::svd
