#pragma once

#include "tools/bus/application/Ports.h"

namespace egt::bus {

/// Read-only local capture file (CSV or VCD; the reader only moves bytes and
/// does not care which importer will parse them). The only place in this
/// context that touches the file system; QFile failures are mapped to Chinese
/// sentences.
class CsvFileReader final : public IBusFileReader {
public:
    explicit CsvFileReader(qint64 maxBytes = kMaxFileBytes);

    QByteArray read(const QString &path) override;

private:
    qint64 m_maxBytes = kMaxFileBytes;
};

} // namespace egt::bus
