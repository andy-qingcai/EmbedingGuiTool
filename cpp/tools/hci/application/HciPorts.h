#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

namespace egt::hci {

struct HciFileSize {
    bool ok = false;
    qint64 size = 0;
    QString error;
};

struct HciFileRead {
    bool ok = false;
    QByteArray data;
    QString error;
};

/// Outbound port of the HCI-log context: where a log file comes from.
///
/// The application layer reads through this interface only; the only adapter
/// today reads from disk (infrastructure/FileSource). Sizes are checked before
/// anything is read, so an oversized file is refused unread.
class HciFilePort {
public:
    virtual ~HciFilePort() = default;

    /// The file's size in bytes. Fills `error` when unknown.
    virtual HciFileSize size(const QString &path) = 0;

    /// The whole file, refusing one larger than `maxBytes`.
    virtual HciFileRead read(const QString &path, qint64 maxBytes) = 0;

    /// Files in a folder that may be btsnoop logs, sorted by name.
    virtual QStringList listFiles(const QString &directory, QString *error) = 0;
};

} // namespace egt::hci
