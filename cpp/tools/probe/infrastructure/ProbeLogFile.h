#pragma once

#include <QFile>
#include <QString>

namespace egt::probe {

/// Append-only per-action log file under the probe session directory.
///
/// Every line is flushed so a killed process still leaves its output on disk.
/// The file stops growing at `maxBytes` and writes one truncation marker; the
/// process keeps running, only the log is capped.
class ProbeLogFile {
public:
    static constexpr qint64 DefaultMaxBytes = 8LL << 20; // 8 MiB

    explicit ProbeLogFile(qint64 maxBytes = DefaultMaxBytes);
    ~ProbeLogFile();

    ProbeLogFile(const ProbeLogFile &) = delete;
    ProbeLogFile &operator=(const ProbeLogFile &) = delete;

    /// Open `path` with a short header. Returns false and fills `error` when
    /// the file cannot be written.
    bool open(const QString &path, const QString &header, QString *error = nullptr);
    void writeLine(const QString &level, const QString &line);
    void close();

    bool isOpen() const;
    QString path() const;
    qint64 bytesWritten() const;
    bool truncated() const;

private:
    QFile m_file;
    QString m_path;
    qint64 m_maxBytes;
    qint64 m_bytes = 0;
    bool m_truncated = false;
};

} // namespace egt::probe
