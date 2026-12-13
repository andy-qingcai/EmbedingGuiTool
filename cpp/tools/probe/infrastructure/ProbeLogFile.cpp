#include "tools/probe/infrastructure/ProbeLogFile.h"

#include <QDateTime>
#include <QFileInfo>
#include <QDir>

#include <algorithm>

namespace egt::probe {

namespace {

QByteArray lineBytes(const QString &level, const QString &line)
{
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss.zzz"));
    return QStringLiteral("[%1] [%2] %3\n").arg(stamp, level, line).toUtf8();
}

} // namespace

ProbeLogFile::ProbeLogFile(qint64 maxBytes) : m_maxBytes(std::max<qint64>(maxBytes, 1))
{
}

ProbeLogFile::~ProbeLogFile()
{
    close();
}

bool ProbeLogFile::open(const QString &path, const QString &header, QString *error)
{
    close();
    m_path = path;
    m_bytes = 0;
    m_truncated = false;

    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath())) {
        if (error != nullptr) {
            *error = QStringLiteral("无法创建日志目录：%1").arg(info.absolutePath());
        }
        return false;
    }
    m_file.setFileName(path);
    if (!m_file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error != nullptr) {
            *error = QStringLiteral("无法写入日志 %1：%2").arg(path, m_file.errorString());
        }
        m_path.clear();
        return false;
    }
    if (!header.isEmpty()) {
        writeLine(QStringLiteral("info"), header);
    }
    return true;
}

void ProbeLogFile::writeLine(const QString &level, const QString &line)
{
    if (!m_file.isOpen()) {
        return;
    }
    if (m_truncated) {
        return;
    }
    const QByteArray bytes = lineBytes(level, line);
    if (m_bytes + bytes.size() > m_maxBytes) {
        const QByteArray marker =
            QStringLiteral("-- 日志超过上限（%1 字节），后续输出不再写入 --\n")
                .arg(m_maxBytes)
                .toUtf8();
        m_file.write(marker);
        m_file.flush();
        m_bytes += marker.size();
        m_truncated = true;
        return;
    }
    m_file.write(bytes);
    m_file.flush();
    m_bytes += bytes.size();
}

void ProbeLogFile::close()
{
    if (m_file.isOpen()) {
        m_file.flush();
        m_file.close();
    }
}

bool ProbeLogFile::isOpen() const
{
    return m_file.isOpen();
}

QString ProbeLogFile::path() const
{
    return m_path;
}

qint64 ProbeLogFile::bytesWritten() const
{
    return m_bytes;
}

bool ProbeLogFile::truncated() const
{
    return m_truncated;
}

} // namespace egt::probe
