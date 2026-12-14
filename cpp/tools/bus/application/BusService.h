#pragma once

#include "tools/bus/application/Api.h"
#include "tools/bus/application/Ports.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace egt::bus {

/// One worker thread for file reads, import parsing and decoding; immutable
/// snapshots out.
///
/// Requests are checked on the caller's thread and posted to a bounded queue.
/// The worker owns the reader, the parsed Capture and the decoders. A load
/// supersedes a queued load; a decode is only accepted when the session is
/// idle, so a worker never has to reconcile a running decode with a new file.
/// Listeners run on the worker (or on the requesting thread for the immediate
/// "loading"/"decoding" snapshot), so the display must marshal them onto the
/// GUI thread.
class BusService final : public IBusApi {
public:
    explicit BusService(std::shared_ptr<IBusFileReader> reader, BusLimits limits = {},
                        int requestQueueCapacity = 8);
    ~BusService() override;

    BusService(const BusService &) = delete;
    BusService &operator=(const BusService &) = delete;

    bool loadFile(const QString &path, QString *error = nullptr) override;
    bool loadFile(const QString &path, CaptureFormat format, QString *error = nullptr) override;
    bool decode(const BusDecodeConfig &config, QString *error = nullptr) override;

    BusSnapshotPtr snapshot() const override;
    void subscribe(IBusListener *listener) override;
    void unsubscribe(IBusListener *listener) override;
    void shutdown(double timeoutSeconds = 3.0) override;

private:
    struct Job {
        enum class Type { Load, Decode };
        Type type = Type::Load;
        QString path;
        CaptureFormat format = CaptureFormat::Auto;
        BusDecodeConfig config;
    };

    bool post(const Job &job, QString *error, const QString &busyMessage);
    void workerLoop();
    void processLoad(const Job &job);
    void processDecode(const Job &job);
    void publish(const std::function<void(BusSnapshot &)> &mutate);
    void fail(const QString &message);

    std::shared_ptr<IBusFileReader> m_reader;
    BusLimits m_limits;

    mutable std::mutex m_mutex;
    std::recursive_mutex m_publishMutex;
    std::condition_variable m_cv;
    std::condition_variable m_doneCv;
    std::deque<Job> m_jobs;
    std::vector<IBusListener *> m_listeners;
    BusSnapshot m_state;
    bool m_closed = false;
    bool m_workerDone = false;
    int m_queueCapacity = 8;
    std::atomic_bool m_cancelRequested{false};

    // worker-owned: only touched while processing a job on the worker thread
    std::shared_ptr<const Capture> m_capture;

    std::thread m_worker;
    std::thread::id m_workerId;
};

} // namespace egt::bus
