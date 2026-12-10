#include "tools/ppk2/infrastructure/fake_capture.h"

#include <QJsonValue>

#include <cmath>

namespace egt::ppk2::infrastructure {

FakeCaptureWriter::FakeCaptureWriter(std::shared_ptr<FakeCaptureRecord> record,
                                     const QString &failOn)
    : m_record(std::move(record))
    , m_failOn(failOn)
{
}

QString FakeCaptureWriter::captureId() const
{
    std::lock_guard<std::mutex> lock(m_record->mutex);
    return m_record->captureId;
}

domain::CaptureMeta FakeCaptureWriter::meta() const
{
    std::lock_guard<std::mutex> lock(m_record->mutex);
    bool ok = false;
    return domain::CaptureMeta::fromJson(m_record->metaDict, &ok);
}

void FakeCaptureWriter::append(const application::SampleBatch &batch)
{
    if (m_failOn == QLatin1String("append")) {
        throw application::CaptureError(QStringLiteral("fake append failure"));
    }
    std::lock_guard<std::mutex> lock(m_record->mutex);
    m_record->appendedSizes.append(batch.size());
    m_record->nSamples += batch.size();
    m_record->appendedCurrents.append(batch.currentUa);
}

void FakeCaptureWriter::updateMeta(const QVariantMap &fields)
{
    if (m_failOn == QLatin1String("update_meta")) {
        throw application::CaptureError(QStringLiteral("fake update_meta failure"));
    }
    std::lock_guard<std::mutex> lock(m_record->mutex);
    ++m_record->updateMetaCalls;
    for (auto it = fields.constBegin(); it != fields.constEnd(); ++it) {
        m_record->metaDict.insert(it.key(), QJsonValue::fromVariant(it.value()));
    }
}

QString FakeCaptureWriter::finalize()
{
    {
        std::lock_guard<std::mutex> lock(m_record->mutex);
        ++m_record->finalizeCalls;
    }
    if (m_record->finalizeGate) {
        m_record->finalizeGate->wait();
    }
    if (m_failOn == QLatin1String("finalize")) {
        throw application::CaptureError(QStringLiteral("fake finalize failure"));
    }
    std::lock_guard<std::mutex> lock(m_record->mutex);
    m_record->finalized = true;
    m_record->metaDict.insert(QStringLiteral("n_samples"), m_record->nSamples);
    m_record->metaDict.insert(QStringLiteral("duration_s"),
                              std::round(static_cast<double>(m_record->nSamples)
                                         / domain::kSampleRateHz * 1e6)
                                  / 1e6);
    bool ok = false;
    m_record->finalizedMeta = domain::CaptureMeta::fromJson(m_record->metaDict, &ok);
    m_record->hasFinalizedMeta = ok;
    if (!m_record->finalizedMeta.path.isEmpty()) {
        m_record->finalizedPath = m_record->finalizedMeta.path;
    } else {
        m_record->finalizedPath = QStringLiteral("/fake/%1.npz").arg(m_record->captureId);
        m_record->finalizedMeta.path = m_record->finalizedPath;
    }
    return m_record->finalizedPath;
}

void FakeCaptureWriter::abort()
{
    std::lock_guard<std::mutex> lock(m_record->mutex);
    ++m_record->abortCalls;
    m_record->aborted = true;
}

FakeCaptureRepository::FakeCaptureRepository(bool failOnCreate, QString failOn)
    : m_failOnCreate(failOnCreate)
    , m_failOn(std::move(failOn))
{
}

std::unique_ptr<application::CaptureWriter> FakeCaptureRepository::start(
    const domain::CaptureMeta &meta)
{
    if (m_failOnCreate) {
        throw application::CaptureError(QStringLiteral("fake create failure"));
    }
    auto record = std::make_shared<FakeCaptureRecord>();
    record->captureId = meta.captureId;
    record->metaDict = meta.toJson();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_captures;
        m_lastRecord = record;
    }
    return std::make_unique<FakeCaptureWriter>(record, m_failOn);
}

std::shared_ptr<FakeCaptureRecord> FakeCaptureRepository::lastRecord() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_lastRecord;
}

} // namespace egt::ppk2::infrastructure
