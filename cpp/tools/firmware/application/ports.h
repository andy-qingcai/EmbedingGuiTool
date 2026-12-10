#pragma once

#include <QByteArray>
#include <QString>

#include <exception>
#include <functional>
#include <utility>

namespace egt::firmware {

/// A compiler image or map larger than this is refused instead of being read.
inline constexpr qint64 kMaxFileBytes = 64LL << 20;

/// What a byte blob looks like before a parser is chosen. The production
/// implementation lives in `infrastructure/format_sniffer.h`; application code
/// only sees this enum through the injected sniffer.
enum class FirmwareFormat {
    Unknown,
    Elf,
    Map,
};

/// Cheap magic/text sniffing used to name a baseline of the wrong kind without
/// guessing from a parser error. Empty means "do not sniff".
using FormatSniffer = std::function<FirmwareFormat(const QByteArray &)>;

/// A request the service refuses before any work is posted.
class FirmwareRequestError : public std::exception {
public:
    explicit FirmwareRequestError(QString message)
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
            return "firmware request error";
        }
    }

private:
    QString m_message;
    mutable QByteArray m_utf8;
};

/// The file could not be read; the Chinese message names the path and reason.
class FileReadError final : public FirmwareRequestError {
public:
    using FirmwareRequestError::FirmwareRequestError;
};

/// Reads a whole file, refusing paths that are missing, unreadable or too large.
///
/// The production adapter enforces the size limit and classifies path errors;
/// tests hand in an in-memory reader. The application layer never opens a file.
class IFileReader {
public:
    virtual ~IFileReader() = default;

    virtual QByteArray read(const QString &path) = 0;
};

} // namespace egt::firmware
