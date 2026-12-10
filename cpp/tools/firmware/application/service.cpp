#include "tools/firmware/application/service.h"

#include "tools/firmware/application/messages.h"
#include "tools/firmware/domain/elf.h"
#include "tools/firmware/domain/errors.h"
#include "tools/firmware/domain/map.h"

#include <QDebug>

#include <algorithm>
#include <chrono>
#include <exception>
#include <functional>
#include <stdexcept>

#ifdef Q_OS_LINUX
#include <pthread.h>
#endif

namespace egt::firmware {

FirmwareService::FirmwareService(std::shared_ptr<IFileReader> reader,
                                 FormatSniffer sniffer,
                                 int requestQueueCapacity)
    : m_reader(std::move(reader))
    , m_sniffer(std::move(sniffer))
    , m_queueCapacity(std::max(1, requestQueueCapacity))
{
    if (!m_reader) {
        throw std::invalid_argument("FirmwareService needs a file reader");
    }
    m_worker = std::thread([this] { workerLoop(); });
    m_workerId = m_worker.get_id();
}

FirmwareService::~FirmwareService()
{
    shutdown(3.0);
    if (m_worker.joinable()) {
        // shutdown() ran on the worker itself (a listener), or another thread
        // is still joining; never leave a joinable std::thread behind.
        m_worker.detach();
    }
}

bool FirmwareService::loadElf(const QString &path, QString *error)
{
    return post(path, JobKind::LoadElf, false, error);
}

bool FirmwareService::loadMap(const QString &path, QString *error)
{
    return post(path, JobKind::LoadMap, false, error);
}

bool FirmwareService::post(const QString &path, JobKind kind, bool baseline, QString *error)
{
    if (path.trimmed().isEmpty()) {
        if (error) {
            *error = messages::pathRequired();
        }
        return false;
    }

    QString failure;
    std::vector<IFirmwareListener *> listeners;
    {
        std::lock_guard<std::recursive_mutex> order(m_publishMutex);
        FirmwareSnapshot snap;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_closed) {
                failure = messages::serviceClosed();
            } else if (static_cast<int>(m_jobs.size()) >= m_queueCapacity) {
                failure = messages::requestQueueFull();
            } else {
                const bool isMap = kind == JobKind::LoadMap;
                m_snapshot.loading = true;
                m_snapshot.pendingPath = path;
                m_snapshot.pendingKind = isMap ? std::optional<QString>(QStringLiteral("map"))
                                               : std::optional<QString>(QStringLiteral("elf"));
                m_snapshot.pendingBaseline = baseline;
                m_snapshot.error.reset();
                m_snapshot.revision += 1;
                listeners = m_listeners;
                snap = m_snapshot;
                m_jobs.push_back(Job{kind, path});
            }
        }
        if (!failure.isEmpty()) {
            if (error) {
                *error = failure;
            }
            return false;
        }
        m_cv.notify_one();
        for (IFirmwareListener *listener : listeners) {
            try {
                listener->onSnapshot(snap);
            } catch (...) {
                // One bad listener must not starve the others.
            }
        }
    }
    return true;
}

bool FirmwareService::compare(const QString &path, QString *error)
{
    if (path.trimmed().isEmpty()) {
        if (error) {
            *error = messages::baselinePathRequired();
        }
        return false;
    }

    QString failure;
    std::vector<IFirmwareListener *> listeners;
    {
        std::lock_guard<std::recursive_mutex> order(m_publishMutex);
        FirmwareSnapshot snap;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_closed) {
                failure = messages::serviceClosed();
            } else if (static_cast<int>(m_jobs.size()) >= m_queueCapacity) {
                failure = messages::requestQueueFull();
            } else if (!m_snapshot.elf && !m_snapshot.map) {
                failure = messages::baselineNeedsCurrent();
            } else {
                const bool isElf = static_cast<bool>(m_snapshot.elf);
                m_snapshot.loading = true;
                m_snapshot.pendingPath = path;
                m_snapshot.pendingKind = isElf ? std::optional<QString>(QStringLiteral("elf"))
                                               : std::optional<QString>(QStringLiteral("map"));
                m_snapshot.pendingBaseline = true;
                m_snapshot.error.reset();
                m_snapshot.revision += 1;
                listeners = m_listeners;
                snap = m_snapshot;
                m_jobs.push_back(Job{JobKind::Baseline, path});
            }
        }
        if (!failure.isEmpty()) {
            if (error) {
                *error = failure;
            }
            return false;
        }
        m_cv.notify_one();
        for (IFirmwareListener *listener : listeners) {
            try {
                listener->onSnapshot(snap);
            } catch (...) {
            }
        }
    }
    return true;
}

bool FirmwareService::clearBaseline(QString *error)
{
    QString failure;
    {
        std::lock_guard<std::recursive_mutex> order(m_publishMutex);
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_closed) {
                failure = messages::serviceClosed();
            } else if (static_cast<int>(m_jobs.size()) >= m_queueCapacity) {
                failure = messages::requestQueueFull();
            } else {
                m_jobs.push_back(Job{JobKind::Clear, QString()});
            }
        }
        if (!failure.isEmpty()) {
            if (error) {
                *error = failure;
            }
            return false;
        }
        m_cv.notify_one();
        // A clear request publishes nothing: the queued job keeps the request
        // order, so the drop happens after any comparison posted earlier.
    }
    return true;
}

FirmwareSnapshot FirmwareService::snapshot() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snapshot;
}

void FirmwareService::subscribe(IFirmwareListener *listener)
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

void FirmwareService::unsubscribe(IFirmwareListener *listener)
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

void FirmwareService::shutdown(double timeoutSeconds)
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
            qWarning("firmware service: worker still alive %.1f s after shutdown",
                     timeoutSeconds);
        }
    }
    // The worker always leaves after the current job (there is no cancel), so
    // this join is bounded by one read+parse rather than hanging forever.
    m_worker.join();
}

void FirmwareService::workerLoop()
{
#ifdef Q_OS_LINUX
    pthread_setname_np(pthread_self(), "firmware-worker");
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
        switch (job.kind) {
        case JobKind::LoadElf:
        case JobKind::LoadMap:
        case JobKind::Baseline:
            processLoad(job);
            break;
        case JobKind::Clear:
            processClear();
            break;
        }
    }
}

void FirmwareService::processLoad(const Job &job)
{
    if (job.kind == JobKind::Baseline) {
        const FirmwareSnapshot current = snapshot();
        if (current.elf) {
            processElfBaseline(job.path, *current.elf);
        } else if (current.map) {
            processMapBaseline(job.path, *current.map);
        } else {
            fail(messages::baselineNeedsCurrent());
        }
        return;
    }

    try {
        const QByteArray data = m_reader->read(job.path);
        if (job.kind == JobKind::LoadElf) {
            auto report = std::make_shared<ElfReport>(parseElf(data, job.path));
            publish([&](FirmwareSnapshot &snap) {
                snap.loading = false;
                snap.pendingPath.reset();
                snap.pendingKind.reset();
                snap.pendingBaseline = false;
                snap.error.reset();
                snap.sourcePath = job.path;
                snap.sourceKind = QStringLiteral("elf");
                snap.elf = report;
                snap.map.reset();
                // The stored comparison describes the old image; a new
                // current report invalidates it.
                snap.baselinePath.reset();
                snap.baselineKind.reset();
                snap.baselineElf.reset();
                snap.baselineMap.reset();
                snap.diff.reset();
            });
        } else {
            auto report = std::make_shared<MapReport>(parseMap(data, job.path));
            publish([&](FirmwareSnapshot &snap) {
                snap.loading = false;
                snap.pendingPath.reset();
                snap.pendingKind.reset();
                snap.pendingBaseline = false;
                snap.error.reset();
                snap.sourcePath = job.path;
                snap.sourceKind = QStringLiteral("map");
                snap.map = report;
                snap.elf.reset();
                snap.baselinePath.reset();
                snap.baselineKind.reset();
                snap.baselineElf.reset();
                snap.baselineMap.reset();
                snap.diff.reset();
            });
        }
    } catch (const FileReadError &exc) {
        // The adapter's message already names the path and the reason.
        fail(exc.message());
    } catch (const FirmwareError &exc) {
        fail(messages::loadFailed(job.path, exc.message()));
    } catch (const std::exception &exc) {
        fail(messages::loadFailed(job.path, QString::fromUtf8(exc.what())));
    } catch (...) {
        fail(messages::loadFailed(job.path, QStringLiteral("未知错误")));
    }
}

void FirmwareService::processElfBaseline(const QString &path, const ElfReport &current)
{
    QByteArray data;
    try {
        data = m_reader->read(path);
    } catch (const FileReadError &exc) {
        fail(exc.message());
        return;
    } catch (const std::exception &exc) {
        fail(messages::compareFailed(path, QString::fromUtf8(exc.what())));
        return;
    }

    if (m_sniffer) {
        const FirmwareFormat format = m_sniffer(data);
        if (format == FirmwareFormat::Map) {
            fail(messages::baselineKindMismatch(path, QStringLiteral("ELF"), QStringLiteral("MAP")));
            return;
        }
    }

    std::shared_ptr<ElfReport> baseline;
    try {
        baseline = std::make_shared<ElfReport>(parseElf(data, path));
    } catch (const ElfError &first) {
        // Could the file parse as the other kind instead? Then this is a type
        // mismatch, not a broken ELF, and the message should say so.
        if (m_sniffer && m_sniffer(data) == FirmwareFormat::Map) {
            fail(messages::baselineKindMismatch(path, QStringLiteral("ELF"), QStringLiteral("MAP")));
            return;
        }
        try {
            parseMap(data, path);
        } catch (const MapError &) {
            fail(messages::compareFailed(path, first.message()));
            return;
        } catch (...) {
            fail(messages::compareFailed(path, first.message()));
            return;
        }
        fail(messages::baselineKindMismatch(path, QStringLiteral("ELF"), QStringLiteral("MAP")));
        return;
    } catch (const std::exception &exc) {
        fail(messages::compareFailed(path, QString::fromUtf8(exc.what())));
        return;
    }

    try {
        auto diff = std::make_shared<FirmwareDiff>(compareElf(*baseline, current));
        publish([&](FirmwareSnapshot &snap) {
            snap.loading = false;
            snap.pendingPath.reset();
            snap.pendingKind.reset();
            snap.pendingBaseline = false;
            snap.error.reset();
            snap.baselinePath = path;
            snap.baselineKind = QStringLiteral("elf");
            snap.baselineElf = baseline;
            snap.baselineMap.reset();
            snap.diff = diff;
        });
    } catch (const FirmwareError &exc) {
        fail(messages::compareFailed(path, exc.message()));
    } catch (const std::exception &exc) {
        fail(messages::compareFailed(path, QString::fromUtf8(exc.what())));
    } catch (...) {
        fail(messages::compareFailed(path, QStringLiteral("未知错误")));
    }
}

void FirmwareService::processMapBaseline(const QString &path, const MapReport &current)
{
    QByteArray data;
    try {
        data = m_reader->read(path);
    } catch (const FileReadError &exc) {
        fail(exc.message());
        return;
    } catch (const std::exception &exc) {
        fail(messages::compareFailed(path, QString::fromUtf8(exc.what())));
        return;
    }

    if (m_sniffer && m_sniffer(data) == FirmwareFormat::Elf) {
        fail(messages::baselineKindMismatch(path, QStringLiteral("MAP"), QStringLiteral("ELF")));
        return;
    }

    std::shared_ptr<MapReport> baseline;
    try {
        baseline = std::make_shared<MapReport>(parseMap(data, path));
    } catch (const MapError &first) {
        if (m_sniffer && m_sniffer(data) == FirmwareFormat::Elf) {
            fail(messages::baselineKindMismatch(path, QStringLiteral("MAP"), QStringLiteral("ELF")));
            return;
        }
        try {
            parseElf(data, path);
        } catch (const ElfError &) {
            fail(messages::compareFailed(path, first.message()));
            return;
        } catch (...) {
            fail(messages::compareFailed(path, first.message()));
            return;
        }
        fail(messages::baselineKindMismatch(path, QStringLiteral("MAP"), QStringLiteral("ELF")));
        return;
    } catch (const std::exception &exc) {
        fail(messages::compareFailed(path, QString::fromUtf8(exc.what())));
        return;
    }

    try {
        auto diff = std::make_shared<FirmwareDiff>(compareMap(*baseline, current));
        publish([&](FirmwareSnapshot &snap) {
            snap.loading = false;
            snap.pendingPath.reset();
            snap.pendingKind.reset();
            snap.pendingBaseline = false;
            snap.error.reset();
            snap.baselinePath = path;
            snap.baselineKind = QStringLiteral("map");
            snap.baselineMap = baseline;
            snap.baselineElf.reset();
            snap.diff = diff;
        });
    } catch (const FirmwareError &exc) {
        fail(messages::compareFailed(path, exc.message()));
    } catch (const std::exception &exc) {
        fail(messages::compareFailed(path, QString::fromUtf8(exc.what())));
    } catch (...) {
        fail(messages::compareFailed(path, QStringLiteral("未知错误")));
    }
}

void FirmwareService::processClear()
{
    // Only the baseline fields: a load posted just after this request may
    // already have set `loading` and must keep it.
    publish([](FirmwareSnapshot &snap) {
        snap.baselinePath.reset();
        snap.baselineKind.reset();
        snap.baselineElf.reset();
        snap.baselineMap.reset();
        snap.diff.reset();
        snap.error.reset();
    });
}

void FirmwareService::fail(const QString &message)
{
    publish([&](FirmwareSnapshot &snap) {
        snap.loading = false;
        snap.pendingPath.reset();
        snap.pendingKind.reset();
        snap.pendingBaseline = false;
        snap.error = message;
    });
}

void FirmwareService::publish(const std::function<void(FirmwareSnapshot &)> &mutate)
{
    std::vector<IFirmwareListener *> listeners;
    FirmwareSnapshot snap;
    {
        std::lock_guard<std::recursive_mutex> order(m_publishMutex);
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            mutate(m_snapshot);
            m_snapshot.revision += 1;
            listeners = m_listeners;
            snap = m_snapshot;
        }
        for (IFirmwareListener *listener : listeners) {
            try {
                listener->onSnapshot(snap);
            } catch (...) {
                // One bad listener must not stop the rest.
            }
        }
    }
}

} // namespace egt::firmware
