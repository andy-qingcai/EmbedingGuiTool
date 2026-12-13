#pragma once

#include "tools/tsprof/application/ports.h"

namespace egt::tsprof {

/// A read-only local `.tstr` file. The only place in this context that touches
/// the file system; it maps `QFile` failures to sentences so the application
/// layer never sees them.
class TsprofFileReader final : public ITsprofFileReader {
public:
    explicit TsprofFileReader(qint64 maxBytes = kMaxFileBytes);

    QByteArray read(const QString &path) override;

private:
    qint64 m_maxBytes = kMaxFileBytes;
};

} // namespace egt::tsprof
