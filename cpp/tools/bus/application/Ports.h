#pragma once

#include "tools/bus/domain/Csv.h"

#include <QByteArray>
#include <QString>

#include <exception>
#include <utility>

namespace egt::bus {

/// A file read the adapter refuses; the message is the displayed sentence.
class BusFileError : public std::exception {
public:
    explicit BusFileError(QString message) : m_message(std::move(message)) {}

    const QString &message() const noexcept { return m_message; }

    const char *what() const noexcept override
    {
        try {
            m_utf8 = m_message.toUtf8();
            return m_utf8.constData();
        } catch (...) {
            return "bus file error";
        }
    }

private:
    QString m_message;
    mutable QByteArray m_utf8;
};

/// Reads a whole capture file (CSV or VCD), refusing missing, unreadable or
/// oversized paths. The application layer never opens a file; tests hand in an
/// in-memory reader.
class IBusFileReader {
public:
    virtual ~IBusFileReader() = default;

    /// Returns the file bytes or throws BusFileError with a Chinese sentence.
    virtual QByteArray read(const QString &path) = 0;
};

} // namespace egt::bus
