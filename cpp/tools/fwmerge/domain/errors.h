#pragma once

#include <QByteArray>
#include <QString>

#include <exception>
#include <optional>
#include <utility>

namespace egt::fwmerge {

/// Base class of the user-facing image failures. Parsers and merge helpers
/// throw these; the application facade turns the message into a returned error
/// string, so nothing escapes to a Qt slot. Messages are Chinese because the
/// pane shows them verbatim.
class FwmergeError : public std::exception {
public:
    explicit FwmergeError(QString message)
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
            return "fwmerge error";
        }
    }

private:
    QString m_message;
    mutable QByteArray m_utf8;
};

/// The image cannot hold the requested bytes (address overflow, size bound).
class ImageError final : public FwmergeError {
public:
    using FwmergeError::FwmergeError;
};

/// The text is not a readable Intel HEX file.
///
/// `line` is the 1-based source line the parser stopped at; it is also part of
/// the message, so a message can be shown without further formatting.
class HexError final : public FwmergeError {
public:
    explicit HexError(QString message, std::optional<int> line = std::nullopt)
        : FwmergeError(line
                           ? QStringLiteral("%1（第 %2 行）").arg(message).arg(*line)
                           : std::move(message))
        , m_line(line)
    {
    }

    std::optional<int> line() const noexcept { return m_line; }

private:
    std::optional<int> m_line;
};

/// A binary image cannot be built or exported with the requested base/gaps.
class BinaryError final : public FwmergeError {
public:
    using FwmergeError::FwmergeError;
};

} // namespace egt::fwmerge
