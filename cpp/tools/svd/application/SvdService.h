#pragma once

#include "tools/svd/application/SvdApi.h"
#include "tools/svd/application/SvdLoadWorker.h"

#include <QObject>
#include <QThread>

#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

namespace egt::svd {

/// The SVD application service: one worker thread for file reads and parsing,
/// immutable snapshots out, pure queries in.
///
/// The service object lives on the thread that constructs it (the GUI thread in
/// the workbench). The worker posts outcomes back to it, so listeners run on
/// the service's thread and the pane needs no bridge.
class SvdService final : public QObject, public ISvdApi {
    Q_OBJECT
public:
    explicit SvdService(std::unique_ptr<ISvdFileLoader> loader,
                        ParseOptions options = {}, QObject *parent = nullptr);
    ~SvdService() override;

    SvdService(const SvdService &) = delete;
    SvdService &operator=(const SvdService &) = delete;

    bool load(const QString &path, QString *error = nullptr) override;
    SvdSnapshotPtr snapshot() const override;

    DecodeOutcome decode(const QString &peripheral, const QString &reg,
                         const QString &valueText) const override;
    AddressOutcome lookupAddress(const QString &addressText) const override;
    DiffOutcome diff(const QString &peripheral, const QString &reg,
                     const QString &oldText, const QString &newText) const override;

    void subscribe(ISvdListener *listener) override;
    void unsubscribe(ISvdListener *listener) override;
    void shutdown(double timeoutSeconds = 3.0) override;

private:
    void handleOutcome(const SvdLoadOutcome &outcome);
    void publish(SvdSnapshotPtr snapshot);
    SvdSnapshotPtr snapshotLocked() const;

    mutable std::mutex m_mutex;
    SvdSnapshotPtr m_snapshot;
    std::vector<ISvdListener *> m_listeners;

    QThread m_thread;
    SvdLoadWorker *m_worker = nullptr;
    std::atomic<quint64> m_generation{0};
    std::atomic<bool> m_shutDown{false};
};

} // namespace egt::svd
