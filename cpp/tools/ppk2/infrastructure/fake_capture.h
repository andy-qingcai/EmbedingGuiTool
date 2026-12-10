#pragma once

#include "tools/ppk2/application/ports.h"
#include "tools/ppk2/infrastructure/fake_gateway.h"

#include <QVariantMap>
#include <QVector>

#include <memory>
#include <mutex>

namespace egt::ppk2::infrastructure {

/// What the fake writer did, shared with the repository for test inspection.
struct FakeCaptureRecord {
    mutable std::mutex mutex;
    QString captureId;
    QJsonObject metaDict;
    QVector<int> appendedSizes;
    qint64 nSamples = 0;
    QVector<QVector<float>> appendedCurrents;
    int updateMetaCalls = 0;
    int finalizeCalls = 0;
    int abortCalls = 0;
    bool aborted = false;
    bool finalized = false;
    QString finalizedPath;
    domain::CaptureMeta finalizedMeta;
    bool hasFinalizedMeta = false;
    std::shared_ptr<Gate> finalizeGate;
};

/// Fake capture writer: records appends/metadata and can fail at any stage.
class FakeCaptureWriter : public application::CaptureWriter {
public:
    FakeCaptureWriter(std::shared_ptr<FakeCaptureRecord> record,
                      const QString &failOn = {});

    QString captureId() const override;
    domain::CaptureMeta meta() const override;
    void append(const application::SampleBatch &batch) override;
    void updateMeta(const QVariantMap &fields) override;
    QString finalize() override;
    void abort() override;

private:
    std::shared_ptr<FakeCaptureRecord> m_record;
    QString m_failOn;
};

/// Fake capture repository creating one record and one writer per capture.
class FakeCaptureRepository : public application::CaptureRepository {
public:
    explicit FakeCaptureRepository(bool failOnCreate = false, QString failOn = {});

    std::unique_ptr<application::CaptureWriter> start(
        const domain::CaptureMeta &meta) override;

    std::shared_ptr<FakeCaptureRecord> lastRecord() const;

private:
    bool m_failOnCreate = false;
    QString m_failOn;
    mutable std::mutex m_mutex;
    std::shared_ptr<FakeCaptureRecord> m_lastRecord;
    int m_captures = 0;
};

} // namespace egt::ppk2::infrastructure
