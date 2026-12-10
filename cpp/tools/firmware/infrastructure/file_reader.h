#pragma once

#include "tools/firmware/application/ports.h"

namespace egt::firmware {

/// A FileReader over the local disk.
///
/// Reads the whole file because both parsers need random access to the bytes.
/// Refuses anything larger than `maxBytes` (64 MiB by default) before reading
/// and turns the usual path failures into Chinese messages that name the path:
/// the pane shows them verbatim.
class FirmwareFileReader final : public IFileReader {
public:
    explicit FirmwareFileReader(qint64 maxBytes = kMaxFileBytes);

    QByteArray read(const QString &path) override;

    qint64 maxBytes() const { return m_maxBytes; }

private:
    qint64 m_maxBytes;
};

} // namespace egt::firmware
