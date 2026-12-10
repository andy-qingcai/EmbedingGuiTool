#pragma once

#include "tools/ppk2/application/clock.h"
#include "tools/ppk2/application/ports.h"
#include "tools/ppk2/domain/model.h"

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QVector>

#include <memory>

class QFile;

namespace egt::ppk2::infrastructure {

inline constexpr char kSpoolSuffix[] = ".ppk2spool";

/// Fixed-length spool record: float32 current + uint8 logic, little-endian.
inline constexpr int kSpoolItemSize = 5;

/// Validate a capture id: ^[A-Za-z0-9_][A-Za-z0-9._-]*$ and no "..".
void validateCaptureId(const QString &captureId);

/// A finalised capture read back from disk (the shared three-key format).
struct NpzCapture {
    QString path;
    domain::CaptureMeta meta;
    QVector<float> currentUa;
    QByteArray logic;
};

/// Load a finalised capture and validate the shared format.
/// Any deviation (bad keys, corrupt JSON, wrong dtypes, unsupported compression)
/// raises CaptureError.
NpzCapture readNpzCapture(const QString &path);

/// One capture being written: spool first, npz on finalize().
class NpzCaptureWriter : public application::CaptureWriter {
public:
    NpzCaptureWriter(QString spoolPath, QString npzPath, std::unique_ptr<QFile> handle,
                     const QJsonObject &meta);
    ~NpzCaptureWriter() override;

    QString captureId() const override;
    domain::CaptureMeta meta() const override;
    void append(const application::SampleBatch &batch) override;
    void updateMeta(const QVariantMap &fields) override;
    QString finalize() override;
    void abort() override;

    QString spoolPath() const { return m_spoolPath; }
    QString npzPath() const { return m_npzPath; }
    qint64 nSamples() const { return m_nSamples; }
    bool isFinalized() const { return m_finalized; }
    bool isAborted() const { return m_aborted; }

private:
    QJsonObject refreshedJson() const;
    void requireOpen(const QString &action) const;
    void closeHandle();

    QString m_spoolPath;
    QString m_npzPath;
    std::unique_ptr<QFile> m_handle;
    QJsonObject m_metaDict;
    qint64 m_nSamples = 0;
    bool m_finalized = false;
    bool m_aborted = false;
};

/// Creates captures under <baseDir>/ppk2_<timestamp>/ (one dir per run).
class NpzCaptureRepository : public application::CaptureRepository {
public:
    explicit NpzCaptureRepository(QString baseDir, application::Clock *clock = nullptr);
    ~NpzCaptureRepository() override;

    std::unique_ptr<application::CaptureWriter> start(
        const domain::CaptureMeta &meta) override;

    QString runDir() const;

private:
    QString ensureRunDir();

    QString m_baseDir;
    application::Clock *m_clock = nullptr;
    std::unique_ptr<application::Clock> m_ownedClock;
    QString m_runDir;
};

} // namespace egt::ppk2::infrastructure
