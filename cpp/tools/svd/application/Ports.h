#pragma once

#include <QByteArray>
#include <QString>

#include <exception>

namespace egt::svd {

/// Largest SVD file read. Vendor files are a few MiB; 64 MiB is the same
/// ceiling the other file-reading tools use.
inline constexpr qint64 kMaxSvdFileBytes = 64LL << 20;

/// A file could not be read (missing, not a file, too large, I/O error). The
/// message is user-facing and names the path/reason.
class SvdFileError final : public std::exception {
public:
    explicit SvdFileError(QString message);
    ~SvdFileError() override = default;

    const QString &message() const noexcept { return m_message; }
    const char *what() const noexcept override;

private:
    QString m_message;
    mutable QByteArray m_utf8;
};

/// The application layer never opens a file; the production adapter in
/// infrastructure does, and tests hand in an in-memory reader.
class ISvdFileLoader {
public:
    virtual ~ISvdFileLoader() = default;

    /// Read the whole file or throw SvdFileError.
    virtual QByteArray read(const QString &path) = 0;
};

} // namespace egt::svd
