#pragma once

#include "tools/tsprof/application/facade.h"
#include "tools/tsprof/application/ports.h"
#include "tools/tsprof/domain/decoder.h"

#include <QByteArray>
#include <QString>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace egt::tsprof {

/// One worker thread for reads and decoding, immutable snapshots out.
///
/// Implements ITsprofApi. Requests are checked on the caller's thread and
/// posted to a bounded queue; the worker owns the reader and the decoder and
/// publishes a fresh snapshot for every state change. Listeners are invoked on
/// the worker (or on the requesting thread for the immediate "loading"
/// snapshot), so the presentation layer must marshal them onto the GUI thread.
///
/// The class is not copyable and not restartable.
class TsprofService final : public ITsprofApi {
public:
    /// `requestQueueCapacity` bounds pending files. When it is full a request
    /// is refused synchronously instead of growing memory.
    explicit TsprofService(std::shared_ptr<ITsprofFileReader> reader,
                           DecodeLimits limits = {},
                           int requestQueueCapacity = 8);
    ~TsprofService() override;

    TsprofService(const TsprofService &) = delete;
    TsprofService &operator=(const TsprofService &) = delete;

    bool loadFile(const QString &path, QString *error = nullptr) override;
    TsprofSnapshot snapshot() const override;
    void subscribe(ITsprofListener *listener) override;
    void unsubscribe(ITsprofListener *listener) override;
    void shutdown(double timeoutSeconds = 3.0) override;

private:
    struct Job {
        QString path;
    };

    bool post(const QString &path, QString *error);
    void workerLoop();
    void processLoad(const Job &job);
    void publish(const std::function<void(TsprofSnapshot &)> &mutate);
    void fail(const QString &message);

    std::shared_ptr<ITsprofFileReader> m_reader;
    DecodeLimits m_limits;

    mutable std::mutex m_mutex; // snapshot, listeners, jobs, closed flag
    std::recursive_mutex m_publishMutex; // serializes snapshot order and listener calls
    std::condition_variable m_cv;
    std::condition_variable m_doneCv;
    std::deque<Job> m_jobs;
    std::vector<ITsprofListener *> m_listeners;
    TsprofSnapshot m_snapshot;
    bool m_closed = false;
    bool m_workerDone = false;
    int m_queueCapacity = 8;
    std::atomic_bool m_cancelRequested{false};
    std::thread m_worker;
    std::thread::id m_workerId;
};

} // namespace egt::tsprof
