#pragma once

#include "tools/bus/application/Ports.h"

namespace egt::bus {

/// Read-only local CSV. The only place in this context that touches the file
/// system; QFile failures are mapped to Chinese sentences.
class CsvFileReader final : public IBusFileReader {
public:
    explicit CsvFileReader(qint64 maxBytes = kMaxFileBytes);

    QByteArray read(const QString &path) override;

private:
    qint64 m_maxBytes = kMaxFileBytes;
};

} // namespace egt::bus
