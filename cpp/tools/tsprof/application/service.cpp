#include "tools/tsprof/application/service.h"

#include "tools/tsprof/application/messages.h"
#include "tools/tsprof/domain/spans.h"

#include <QDebug>

#include <algorithm>
#include <chrono>
#include <exception>
#include <stdexcept>

#ifdef Q_OS_LINUX
#include <pthread.h>
#endif

namespace egt::tsprof {

TsprofService::TsprofService(std::shared_ptr<ITsprofFileReader> reader,
                             DecodeLimits limits,
                             int requestQueueCapacity)
    : m_reader(std::move(reader))
    , m_limits(std::move(limits))
    , m_queueCapacity(std::max(1, requestQueueCapacity))
{
    if (!m_reader) {
        throw std::invalid_argument("TsprofService needs a file reader");
    }
    // The cancellation hook belongs to this service, not to the caller's
    // DecodeLimits copy. A caller-supplied predicate is still honoured.
    auto userCancelled = m_limits.cancelled;
    m_limits.cancelled = [this, userCancelled] {
        return m_cancelRequested.load() || (userCancelled && userCancelled());
    };
    m_worker = std::thread([this] { workerLoop(); });
    m_workerId = m_worker.get_id();
}

TsprofService::~TsprofService()
{
    shutdown(3.0);
    if (m_worker.joinable()) {
        // shutdown() ran on the worker itself (a listener), or another thread
        // is still joining; never leave a joinable std::thread behind.
        m_worker.detach();
    }
}

bool TsprofService::loadFile(const QString &path, QString *error)
{
    return post(path, error);
}

bool TsprofService::post(const QString &path, QString *error)
{
    if (path.trimmed().isEmpty()) {
        if (error) {
            *error = messages::pathRequired();
        }
        return false;
    }

    QString failure;
    std::vector<ITsprofListener *> listeners;
    {
        std::lock_guard<std::recursive_mutex> order(m_publishMutex);
        TsprofSnapshot snap;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_closed) {
                failure = messages::serviceClosed();
            } else if (int(m_jobs.size()) >= m_queueCapacity) {
                failure = messages::requestQueueFull();
            } else {
                m_snapshot.loading = true;
                m_snapshot.pendingPath = path;
                m_snapshot.error.reset();
                m_snapshot.notice.reset();
                m_snapshot.revision += 1;
                listeners = m_listeners;
                snap = m_snapshot;
                m_jobs.push_back(Job{path});
            }
        }
        if (!failure.isEmpty()) {
            if (error) {
                *error = failure;
            }
            return false;
        }
        m_cv.notify_one();
        for (ITsprofListener *listener : listeners) {
            try {
                listener->onSnapshot(snap);
            } catch (...) {
                // One bad listener must not starve the others.
            }
        }
    }
    return true;
}

TsprofSnapshot TsprofService::snapshot() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snapshot;
}

void TsprofService::subscribe(ITsprofListener *listener)
{
    if (listener == nullptr) {
        throw std::invalid_argument("listener must not be null");
    }
    // Same lock order as publish(): the publish mutex first, so adding is
    // ordered against an in-flight dispatch.
    std::lock_guard<std::recursive_mutex> order(m_publishMutex);
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_closed) {
        return;
    }
    m_listeners.push_back(listener);
}

void TsprofService::unsubscribe(ITsprofListener *listener)
{
    // publish() holds the publish mutex across every listener callback, so
    // waiting for it guarantees that no callback is in flight when this
    // returns. The display deletes the bridge right afterwards.
    std::lock_guard<std::recursive_mutex> order(m_publishMutex);
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = std::find(m_listeners.begin(), m_listeners.end(), listener);
    if (it != m_listeners.end()) {
        m_listeners.erase(it);
    }
}

void TsprofService::shutdown(double timeoutSeconds)
{
    {
        std::lock_guard<std::recursive_mutex> order(m_publishMutex);
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_closed) {
            return;
        }
        m_closed = true;
        m_listeners.clear();
    }
    m_cancelRequested.store(true);
    m_cv.notify_all();

    if (!m_worker.joinable()) {
        return;
    }
    if (std::this_thread::get_id() == m_workerId) {
        return; // a listener shut the service down from the worker itself
    }
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        const auto budget = std::chrono::milliseconds(
            static_cast<long long>(std::max(0.0, timeoutSeconds) * 1000.0));
        if (!m_doneCv.wait_for(lock, budget, [this] { return m_workerDone; })) {
            qWarning("tsprof service: worker still alive %.1f s after shutdown", timeoutSeconds);
        }
    }
    // Decoding checks the cancellation flag, so this join is bounded by the
    // current file read rather than hanging forever.
    m_worker.join();
}

void TsprofService::workerLoop()
{
#ifdef Q_OS_LINUX
    pthread_setname_np(pthread_self(), "tsprof-worker");
#endif
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_cv.wait(lock, [this] { return m_closed || !m_jobs.empty(); });
            if (m_closed) {
                m_workerDone = true;
                m_doneCv.notify_all();
                return;
            }
            job = m_jobs.front();
            m_jobs.pop_front();
        }
        processLoad(job);
    }
}

void TsprofService::processLoad(const Job &job)
{
    QByteArray data;
    try {
        data = m_reader->read(job.path);
    } catch (const FileReadError &exc) {
        fail(exc.message());
        return;
    } catch (const std::exception &exc) {
        fail(messages::decodeFailed(job.path, QString::fromUtf8(exc.what())));
        return;
    } catch (...) {
        fail(messages::decodeFailed(job.path, QStringLiteral("未知读取错误")));
        return;
    }

    std::shared_ptr<const Analysis> report;
    QString notice;
    try {
        DecodeResult decoded = decodeTrace(data, m_limits);
        if (!decoded.ok) {
            fail(messages::decodeFailed(job.path, decoded.error));
            return;
        }

        auto analysis = std::make_shared<Analysis>(
            analyze(std::move(decoded.trace), m_limits.maxAnomalies));
        if (!analysis->trace.decodeError.isEmpty()) {
            notice = analysis->trace.decodeError;
        } else if (analysis->trace.resyncs > 0) {
            if (analysis->trace.rolledBackRecords > 0) {
                notice = QStringLiteral("检测到 %1 处损坏，已重同步；回滚 %2 条记录，丢弃 %3 字节")
                             .arg(analysis->trace.resyncs)
                             .arg(analysis->trace.rolledBackRecords)
                             .arg(analysis->trace.corruptedBytes);
            } else {
                notice = QStringLiteral("检测到 %1 处损坏，已跳过 %2 字节并恢复帧对齐")
                             .arg(analysis->trace.resyncs)
                             .arg(analysis->trace.corruptedBytes);
            }
        } else if (analysis->suppressedAnomalies > 0) {
            notice = QStringLiteral("异常超过上限，已省略 %1 条").arg(analysis->suppressedAnomalies);
        }
        report = std::move(analysis);
    } catch (const std::exception &exc) {
        fail(messages::decodeFailed(job.path, QString::fromUtf8(exc.what())));
        return;
    } catch (...) {
        fail(messages::decodeFailed(job.path, QStringLiteral("解码时发生未知错误")));
        return;
    }

    publish([&](TsprofSnapshot &snap) {
        snap.loading = false;
        snap.pendingPath.reset();
        snap.sourcePath = job.path;
        snap.report = report;
        snap.error.reset();
        snap.notice = notice.isEmpty() ? std::optional<QString>() : std::optional<QString>(notice);
    });
}

void TsprofService::fail(const QString &message)
{
    publish([&](TsprofSnapshot &snap) {
        snap.loading = false;
        snap.pendingPath.reset();
        snap.error = message;
    });
}

void TsprofService::publish(const std::function<void(TsprofSnapshot &)> &mutate)
{
    std::vector<ITsprofListener *> listeners;
    TsprofSnapshot snap;
    {
        std::lock_guard<std::recursive_mutex> order(m_publishMutex);
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            mutate(m_snapshot);
            m_snapshot.revision += 1;
            listeners = m_listeners;
            snap = m_snapshot;
        }
        for (ITsprofListener *listener : listeners) {
            try {
                listener->onSnapshot(snap);
            } catch (...) {
                // One bad listener must not stop the rest.
            }
        }
    }
}

} // namespace egt::tsprof
