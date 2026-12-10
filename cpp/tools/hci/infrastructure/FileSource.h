#pragma once

#include "tools/hci/application/HciPorts.h"

namespace egt::hci {

/// A read-only local file: its size, and its bytes up to a limit. The only
/// place the HCI-log context touches the file system; it maps QFile failures
/// to sentences so the application layer never sees them.
class FileSource : public HciFilePort {
public:
    HciFileSize size(const QString &path) override;
    HciFileRead read(const QString &path, qint64 maxBytes) override;
    QStringList listFiles(const QString &directory, QString *error) override;
};

} // namespace egt::hci
