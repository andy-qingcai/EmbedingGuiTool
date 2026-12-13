#pragma once

#include <QByteArray>
#include <QString>

#include <exception>
#include <utility>

namespace egt::fwmerge {

/// A raw source larger than this is refused instead of being read. A 64 MiB
/// image needs roughly 170 MiB of Intel HEX text.
inline constexpr qint64 kMaxSourceFileBytes = 256LL << 20;

/// A request or file operation the facade refuses with a Chinese message.
class FwmergeRequestError : public std::exception {
public:
    explicit FwmergeRequestError(QString message)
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
            return "fwmerge request error";
        }
    }

private:
    QString m_message;
    mutable QByteArray m_utf8;
};

/// The file could not be read or written; the Chinese message names the path
/// and the reason.
class FileStoreError final : public FwmergeRequestError {
public:
    using FwmergeRequestError::FwmergeRequestError;
};

/// Reads and writes whole files. The production adapter enforces the size
/// bound and classifies path errors; tests hand in an in-memory store. The
/// application layer never opens a file itself.
class IImageStore {
public:
    virtual ~IImageStore() = default;

    virtual QByteArray read(const QString &path) = 0;
    virtual void write(const QString &path, const QByteArray &bytes) = 0;
};

} // namespace egt::fwmerge
