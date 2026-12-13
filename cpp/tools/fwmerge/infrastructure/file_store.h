#pragma once

#include "tools/fwmerge/application/ports.h"

namespace egt::fwmerge {

/// Whole-file adapter over QFile/QSaveFile.
///
/// Reads are capped at `maxFileBytes` (stat first, then the actual read so a
/// file that grew cannot slip through); writes go through QSaveFile so a failed
/// export never leaves a truncated target. All errors are Chinese and name the
/// path.
class FileImageStore final : public IImageStore {
public:
    explicit FileImageStore(qint64 maxFileBytes = kMaxSourceFileBytes);

    QByteArray read(const QString &path) override;
    void write(const QString &path, const QByteArray &bytes) override;

private:
    qint64 m_maxFileBytes;
};

} // namespace egt::fwmerge
