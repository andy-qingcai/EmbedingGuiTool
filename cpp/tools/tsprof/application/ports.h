#pragma once

#include <QByteArray>
#include <QString>

#include <exception>
#include <utility>

namespace egt::tsprof {

/// A `.tstr` trace larger than this is refused instead of being read.
inline constexpr qint64 kMaxFileBytes = 64LL << 20;

/// A request the service or the file adapter refuses before doing the work.
class TsprofRequestError : public std::exception {
public:
    explicit TsprofRequestError(QString message)
        : m_message(std::move(message))
    {
    }

    const QString &message() const noexcept { return m_message; }

    const char *what() const noexcept override
    {
        try {
            m_utf8 = m_message.toUtf8();
            return m_utf8.constData();
        } catch (...) {
            return "tsprof request error";
        }
    }

private:
    QString m_message;
    mutable QByteArray m_utf8;
};

/// The file could not be read; the message names the path and the reason.
class FileReadError final : public TsprofRequestError {
public:
    using TsprofRequestError::TsprofRequestError;
};

/// Reads a whole trace file, refusing missing, unreadable or oversized paths.
///
/// The production adapter enforces the size limit and maps `QFile` failures to
/// sentences; tests hand in an in-memory reader. The application layer never
/// opens a file.
class ITsprofFileReader {
public:
    virtual ~ITsprofFileReader() = default;

    virtual QByteArray read(const QString &path) = 0;
};

} // namespace egt::tsprof
