#pragma once

#include "tools/firmware/application/facade.h"
#include "tools/firmware/application/ports.h"

#include <QByteArray>
#include <QString>

#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace egt::firmware {

/// One worker thread for reads and parses, immutable snapshots out.
///
/// Implements IFirmwareApi. Requests are checked on the caller's thread and
/// posted to a bounded queue; the worker owns the reader and the parsers and
/// publishes a fresh snapshot for every state change. Listeners are invoked on
/// the worker (or on the requesting thread for the synchronous "loading"
/// snapshot), so the presentation layer must marshal them onto the GUI thread.
///
/// The class is not copyable and not restartable.
class FirmwareService final : public IFirmwareApi {
public:
    /// `requestQueueCapacity` bounds the pending jobs. When it is full a
    /// request is refused synchronously with a Chinese error instead of
    /// growing memory.
    explicit FirmwareService(std::shared_ptr<IFileReader> reader,
                             FormatSniffer sniffer = {},
                             int requestQueueCapacity = 64);
    ~FirmwareService() override;

    FirmwareService(const FirmwareService &) = delete;
    FirmwareService &operator=(const FirmwareService &) = delete;

    bool loadElf(const QString &path, QString *error = nullptr) override;
    bool loadMap(const QString &path, QString *error = nullptr) override;
    bool compare(const QString &path, QString *error = nullptr) override;
    bool clearBaseline(QString *error = nullptr) override;

    FirmwareSnapshot snapshot() const override;
    void subscribe(IFirmwareListener *listener) override;
    void unsubscribe(IFirmwareListener *listener) override;
    void shutdown(double timeoutSeconds = 3.0) override;

private:
    enum class JobKind {
        LoadElf,
        LoadMap,
        Baseline,
        Clear,
    };

    struct Job {
        JobKind kind = JobKind::LoadElf;
        QString path;
    };

    bool post(const QString &path, JobKind kind, bool baseline, QString *error);
    void workerLoop();
    void processLoad(const Job &job);
    void processElfBaseline(const QString &path, const ElfReport &current);
    void processMapBaseline(const QString &path, const MapReport &current);
    void processClear();
    void publish(const std::function<void(FirmwareSnapshot &)> &mutate);
    void fail(const QString &message);

    std::shared_ptr<IFileReader> m_reader;
    FormatSniffer m_sniffer;

    mutable std::mutex m_mutex; // snapshot, listeners, jobs, closed flag
    std::recursive_mutex m_publishMutex; // serializes snapshot order and listener calls
    std::condition_variable m_cv;
    std::condition_variable m_doneCv;
    std::deque<Job> m_jobs;
    std::vector<IFirmwareListener *> m_listeners;
    FirmwareSnapshot m_snapshot;
    bool m_closed = false;
    bool m_workerDone = false;
    int m_queueCapacity = 64;
    std::thread m_worker;
    std::thread::id m_workerId;
};

} // namespace egt::firmware
