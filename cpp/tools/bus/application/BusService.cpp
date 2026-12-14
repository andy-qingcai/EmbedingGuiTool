#include "tools/bus/application/BusService.h"

#include "tools/bus/application/Messages.h"
#include "tools/bus/domain/Decoder.h"
#include "tools/bus/domain/Import.h"

#include <QDebug>

#include <algorithm>
#include <chrono>
#include <exception>
#include <stdexcept>

#ifdef Q_OS_LINUX
#include <pthread.h>
#endif

namespace egt::bus {
namespace {

bool containsChannel(const QStringList &channels, const QString &name)
{
    for (const QString &channel : channels) {
        if (channel.compare(name, Qt::CaseInsensitive) == 0) {
            return true;
        }
    }
    return false;
}

} // namespace

BusService::BusService(std::shared_ptr<IBusFileReader> reader, BusLimits limits,
                       int requestQueueCapacity)
    : m_reader(std::move(reader))
    , m_limits(limits)
    , m_queueCapacity(std::max(1, requestQueueCapacity))
{
    if (!m_reader) {
        throw std::invalid_argument("BusService needs a capture file reader");
    }
    m_limits.maxFileBytes = std::max<qint64>(m_limits.maxFileBytes, 1);
    m_limits.maxChannels = std::max(m_limits.maxChannels, 1);
    m_limits.maxRows = std::max(m_limits.maxRows, 1);
    m_limits.maxTransitions = std::max(m_limits.maxTransitions, 1);
    m_limits.maxEvents = std::max(m_limits.maxEvents, 1);
    m_worker = std::thread([this] { workerLoop(); });
    m_workerId = m_worker.get_id();
}

BusService::~BusService()
{
    shutdown(3.0);
    if (m_worker.joinable()) {
        // shutdown() ran on the worker itself, or another thread is joining;
        // never leave a joinable std::thread behind.
        m_worker.detach();
    }
}

bool BusService::loadFile(const QString &path, QString *error)
{
    return loadFile(path, CaptureFormat::Auto, error);
}

bool BusService::loadFile(const QString &path, CaptureFormat format, QString *error)
{
    if (path.trimmed().isEmpty()) {
        if (error != nullptr) {
            *error = messages::pathRequired();
        }
        return false;
    }
    Job job;
    job.type = Job::Type::Load;
    job.path = path;
    job.format = format;
    return post(job, error, messages::alreadyDecoding());
}

bool BusService::decode(const BusDecodeConfig &config, QString *error)
{
    const QString structural = validateDecodeConfig(config);
    if (!structural.isEmpty()) {
        if (error != nullptr) {
            *error = structural;
        }
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_state.channelNames.isEmpty()) {
            if (error != nullptr) {
                *error = messages::notLoaded();
            }
            return false;
        }
        QString missing;
        const QString absent = validateDecodeChannels(config, m_state.channelNames, &missing);
        if (!absent.isEmpty()) {
            if (error != nullptr) {
                *error = absent;
            }
            return false;
        }
    }
    Job job;
    job.type = Job::Type::Decode;
    job.config = config;
    return post(job, error, messages::alreadyDecoding());
}

bool BusService::post(const Job &job, QString *error, const QString &busyMessage)
{
    QString failure;
    std::vector<IBusListener *> listeners;
    BusSnapshotPtr snapshot;
    {
        std::lock_guard<std::recursive_mutex> order(m_publishMutex);
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_closed) {
                failure = messages::serviceClosed();
            } else if (isBusy(m_state.state)) {
                // A load may supersede a queued load, but never a running
                // decode; a decode is only accepted while the session is idle.
                const bool loadWhileLoading =
                    job.type == Job::Type::Load && m_state.state == BusState::Loading;
                if (!loadWhileLoading) {
                    failure = job.type == Job::Type::Load && m_state.state == BusState::Decoding
                        ? busyMessage
                        : (m_state.state == BusState::Loading ? messages::alreadyLoading()
                                                             : messages::alreadyDecoding());
                }
            }
            if (failure.isEmpty()) {
                if (int(m_jobs.size()) >= m_queueCapacity) {
                    const auto queued = std::find_if(
                        m_jobs.begin(), m_jobs.end(),
                        [&job](const Job &pending) { return pending.type == job.type; });
                    if (queued != m_jobs.end()) {
                        m_jobs.erase(queued);
                    } else if (job.type == Job::Type::Load) {
                        failure = messages::requestQueueFull();
                    } else {
                        failure = messages::requestQueueFull();
                    }
                }
            }
            if (failure.isEmpty()) {
                // One queued request per kind is enough: a newer one supersedes
                // the queued one.
                m_jobs.erase(std::remove_if(m_jobs.begin(), m_jobs.end(),
                                            [&job](const Job &pending) {
                                                return pending.type == job.type;
                                            }),
                             m_jobs.end());
                m_jobs.push_back(job);
                if (job.type == Job::Type::Load) {
                    m_state.state = BusState::Loading;
                    m_state.pendingPath = job.path;
                } else {
                    m_state.state = BusState::Decoding;
                    m_state.protocol = job.config.protocol;
                    m_state.pendingPath.clear();
                }
                m_state.error.clear();
                m_state.notice.clear();
                m_state.revision += 1;
                listeners = m_listeners;
                snapshot = std::make_shared<const BusSnapshot>(m_state);
            }
        }
        if (!failure.isEmpty()) {
            if (error != nullptr) {
                *error = failure;
            }
            return false;
        }
        m_cv.notify_one();
        for (IBusListener *listener : listeners) {
            try {
                listener->onSnapshot(snapshot);
            } catch (...) {
                // One bad listener must not starve the others.
            }
        }
    }
    return true;
}

BusSnapshotPtr BusService::snapshot() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return std::make_shared<const BusSnapshot>(m_state);
}

void BusService::subscribe(IBusListener *listener)
{
    if (listener == nullptr) {
        throw std::invalid_argument("listener must not be null");
    }
    std::lock_guard<std::recursive_mutex> order(m_publishMutex);
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_closed) {
        return;
    }
    m_listeners.push_back(listener);
}

void BusService::unsubscribe(IBusListener *listener)
{
    // publish() holds the publish mutex across listener callbacks, so waiting
    // for it guarantees no callback is in flight when this returns.
    std::lock_guard<std::recursive_mutex> order(m_publishMutex);
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto found = std::find(m_listeners.begin(), m_listeners.end(), listener);
    if (found != m_listeners.end()) {
        m_listeners.erase(found);
    }
}

void BusService::shutdown(double timeoutSeconds)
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
            qWarning("bus service: worker still alive %.1f s after shutdown", timeoutSeconds);
        }
    }
    m_worker.join();
}

void BusService::workerLoop()
{
#ifdef Q_OS_LINUX
    pthread_setname_np(pthread_self(), "bus-worker");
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
        try {
            if (job.type == Job::Type::Load) {
                processLoad(job);
            } else {
                processDecode(job);
            }
        } catch (const std::exception &exception) {
            fail(messages::workerFailed(QString::fromUtf8(exception.what())));
        } catch (...) {
            fail(messages::workerFailed(QStringLiteral("未知异常")));
        }
    }
}

void BusService::processLoad(const Job &job)
{
    publish([&](BusSnapshot &snapshot) {
        snapshot.state = BusState::Loading;
        snapshot.pendingPath = job.path;
        snapshot.error.clear();
    });

    QByteArray data;
    try {
        data = m_reader->read(job.path);
    } catch (const BusFileError &error) {
        fail(error.message());
        return;
    } catch (const std::exception &error) {
        fail(messages::csvFailed(job.path, QString::fromUtf8(error.what())));
        return;
    } catch (...) {
        fail(messages::csvFailed(job.path, QStringLiteral("未知读取错误")));
        return;
    }

    CaptureImportLimits limits;
    limits.maxBytes = m_limits.maxFileBytes;
    limits.maxChannels = m_limits.maxChannels;
    limits.maxRows = m_limits.maxRows;
    limits.maxTransitions = m_limits.maxTransitions;
    limits.cancelled = [this] { return m_cancelRequested.load(); };

    const CaptureFormat format = job.format == CaptureFormat::Auto
        ? detectCaptureFormat(data)
        : job.format;
    CaptureParseResult parsed = parseCapture(data, format, limits);
    if (parsed.cancelled) {
        return;
    }
    if (!parsed.ok) {
        fail(messages::csvFailed(job.path, parsed.error));
        return;
    }

    auto capture = std::make_shared<const Capture>(std::move(parsed.capture));
    m_capture = capture;
    QString notice = parsed.warnings.join(QStringLiteral("；"));
    publish([&](BusSnapshot &snapshot) {
        snapshot.state = BusState::Ready;
        snapshot.pendingPath.clear();
        snapshot.path = job.path;
        snapshot.fileSize = data.size();
        snapshot.format = format;
        snapshot.channelNames = capture->channelNames();
        snapshot.rows = capture->rowCount();
        snapshot.transitions = capture->transitionTotal();
        snapshot.startTime = capture->startTime();
        snapshot.endTime = capture->endTime();
        snapshot.events.clear();
        snapshot.totalEvents = 0;
        snapshot.stats = DecodeStats{};
        snapshot.eventsTruncated = false;
        snapshot.error.clear();
        snapshot.notice = notice;
    });
}

void BusService::processDecode(const Job &job)
{
    std::shared_ptr<const Capture> capture = m_capture;
    if (!capture) {
        fail(messages::notLoaded());
        return;
    }
    DecodeResult decoded = runDecode(*capture, job.config, DecodeLimits{m_limits.maxEvents});
    if (!decoded.ok) {
        fail(messages::decodeFailed(decoded.error));
        return;
    }
    const int stored = int(decoded.events.size());
    const int total = decoded.stats.events;
    QString notice;
    if (decoded.truncated || total > stored) {
        notice = QStringLiteral("事件共 %1 条，只显示前 %2 条（统计仍按全部事件计算）")
                     .arg(total)
                     .arg(stored);
    }
    publish([&](BusSnapshot &snapshot) {
        snapshot.state = BusState::Ready;
        snapshot.pendingPath.clear();
        snapshot.protocol = job.config.protocol;
        snapshot.events = std::move(decoded.events);
        snapshot.totalEvents = total;
        snapshot.stats = decoded.stats;
        snapshot.eventsTruncated = decoded.truncated || total > stored;
        snapshot.error.clear();
        snapshot.notice = notice;
    });
}

void BusService::fail(const QString &message)
{
    publish([&](BusSnapshot &snapshot) {
        snapshot.state = BusState::Error;
        snapshot.pendingPath.clear();
        snapshot.error = message;
    });
}

void BusService::publish(const std::function<void(BusSnapshot &)> &mutate)
{
    std::vector<IBusListener *> listeners;
    BusSnapshotPtr snapshot;
    {
        std::lock_guard<std::recursive_mutex> order(m_publishMutex);
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            mutate(m_state);
            m_state.revision += 1;
            listeners = m_listeners;
            snapshot = std::make_shared<const BusSnapshot>(m_state);
        }
        for (IBusListener *listener : listeners) {
            try {
                listener->onSnapshot(snapshot);
            } catch (...) {
                // One bad listener must not stop the rest.
            }
        }
    }
}

} // namespace egt::bus
