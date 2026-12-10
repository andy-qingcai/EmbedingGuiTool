#pragma once

#include <QByteArray>
#include <QString>

#include <exception>
#include <optional>
#include <utility>

namespace egt::firmware {

/// Base class of the user-facing firmware-analysis failures. Parsers throw these
/// and the worker turns the message into a snapshot error; nothing escapes to a
/// Qt slot. The messages are Chinese because the pane shows them verbatim.
class FirmwareError : public std::exception {
public:
    explicit FirmwareError(QString message)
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
            return "firmware error";
        }
    }

private:
    QString m_message;
    mutable QByteArray m_utf8;
};

/// The bytes are not a readable ELF file (bad magic, truncated, bad fields).
class ElfError final : public FirmwareError {
public:
    using FirmwareError::FirmwareError;
};

/// The text is not a readable GNU ld map file.
///
/// `line` is the 1-based source line the parser stopped at; it is also part of
/// the message, so a message can be shown without further formatting.
class MapError final : public FirmwareError {
public:
    explicit MapError(QString message, std::optional<int> line = std::nullopt)
        : FirmwareError(line ? QStringLiteral("%1（第 %2 行）").arg(message).arg(*line) : message)
        , m_line(line)
    {
    }

    std::optional<int> line() const noexcept { return m_line; }

private:
    std::optional<int> m_line;
};

/// Two reports cannot be compared (different kinds, or a broken delta).
class DiffError final : public FirmwareError {
public:
    using FirmwareError::FirmwareError;
};

} // namespace egt::firmware
