#pragma once

#include <QString>

#include <memory>

/// Small typed wrapper around an INI file. Tools receive it through the
/// injected ServiceRegistry; there is no global settings singleton.
class Settings {
public:
    explicit Settings(const QString &filePath);

    QString stringValue(const QString &key, const QString &fallback = {}) const;
    bool boolValue(const QString &key, bool fallback = false) const;
    int intValue(const QString &key, int fallback = 0) const;
    QByteArray bytesValue(const QString &key) const;
    void setValue(const QString &key, const QVariant &value);
    void sync();

private:
    QString m_filePath;
};

std::shared_ptr<Settings> openSettings(const QString &workspace);
