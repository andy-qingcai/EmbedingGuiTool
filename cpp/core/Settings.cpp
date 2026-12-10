#include "core/Settings.h"

#include <QDir>
#include <QSettings>
#include <QStandardPaths>

Settings::Settings(const QString &filePath) : m_filePath(filePath) {}

QString Settings::stringValue(const QString &key, const QString &fallback) const
{
    QSettings settings(m_filePath, QSettings::IniFormat);
    return settings.value(key, fallback).toString();
}

bool Settings::boolValue(const QString &key, bool fallback) const
{
    QSettings settings(m_filePath, QSettings::IniFormat);
    return settings.value(key, fallback).toBool();
}

int Settings::intValue(const QString &key, int fallback) const
{
    QSettings settings(m_filePath, QSettings::IniFormat);
    return settings.value(key, fallback).toInt();
}

QByteArray Settings::bytesValue(const QString &key) const
{
    QSettings settings(m_filePath, QSettings::IniFormat);
    return settings.value(key).toByteArray();
}

void Settings::setValue(const QString &key, const QVariant &value)
{
    QSettings settings(m_filePath, QSettings::IniFormat);
    settings.setValue(key, value);
}

void Settings::sync()
{
    QSettings settings(m_filePath, QSettings::IniFormat);
    settings.sync();
}

std::shared_ptr<Settings> openSettings(const QString &workspace)
{
    // Prefer the platform config dir; fall back to the workspace when the
    // config dir is unavailable (portable/embedded runs).
    QString dir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
    if (dir.isEmpty()) {
        dir = QDir(workspace).filePath(QStringLiteral(".egt-cpp"));
        QDir().mkpath(dir);
    }
    return std::make_shared<Settings>(QDir(dir).filePath(QStringLiteral("egt-cpp.ini")));
}
