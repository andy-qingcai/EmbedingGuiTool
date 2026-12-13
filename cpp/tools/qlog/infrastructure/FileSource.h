#pragma once

#include "tools/qlog/application/QlogPorts.h"

namespace egt::qlog {

/// Read-only local files. The only place the QuickLog context touches the
/// file system for stream / ELF input; QFile failures become sentences.
class FileSource : public QlogFilePort {
public:
    QlogFileInfo size(const QString &path) override;
    QlogFileRead read(const QString &path, qint64 maxBytes) override;
};

} // namespace egt::qlog
