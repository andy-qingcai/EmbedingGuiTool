#include "tools/svd/application/SvdService.h"

#include "tools/svd/application/Ports.h"

#include <QDebug>

#include <algorithm>
#include <limits>
#include <utility>

namespace egt::svd {

SvdService::SvdService(std::unique_ptr<ISvdFileLoader> loader, ParseOptions options,
                       QObject *parent)
    : QObject(parent)
{
    auto initial = std::make_shared<SvdSnapshot>();
    initial->state = SvdSnapshot::State::Empty;
    m_snapshot = initial;

    m_thread.setObjectName(QStringLiteral("svd-worker"));
    m_worker = new SvdLoadWorker(std::move(loader), options);
    m_worker->moveToThread(&m_thread);
    m_worker->setCompletion([this](SvdLoadOutcome outcome) {
        QMetaObject::invokeMethod(
            this,
            [this, outcome = std::move(outcome)]() { handleOutcome(outcome); },
            Qt::QueuedConnection);
    });
    QObject::connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    m_thread.start();
}

SvdService::~SvdService()
{
    shutdown(3.0);
}

bool SvdService::load(const QString &path, QString *error)
{
    if (error != nullptr) {
        error->clear();
    }
    if (m_shutDown.load()) {
        if (error != nullptr) {
            *error = QStringLiteral("SVD 服务已关闭");
        }
        return false;
    }
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty()) {
        if (error != nullptr) {
            *error = QStringLiteral("SVD 文件路径不能为空");
        }
        return false;
    }

    const quint64 generation = ++m_generation;
    m_worker->setLatestGeneration(generation);

    {
        const SvdSnapshotPtr previous = snapshotLocked();
        auto loading = std::make_shared<SvdSnapshot>(*previous);
        loading->revision = previous->revision + 1;
        loading->state = SvdSnapshot::State::Loading;
        loading->pendingPath = trimmed;
        loading->error.clear();
        publish(loading);
    }

    SvdLoadWorker *worker = m_worker;
    const bool posted = QMetaObject::invokeMethod(
        worker,
        [worker, generation, trimmed]() { worker->load(generation, trimmed); },
        Qt::QueuedConnection);
    if (!posted) {
        SvdLoadOutcome failed;
        failed.generation = generation;
        failed.path = trimmed;
        failed.error = QStringLiteral("无法启动 SVD 解析任务");
        handleOutcome(failed);
        if (error != nullptr) {
            *error = failed.error;
        }
        return false;
    }
    return true;
}

SvdSnapshotPtr SvdService::snapshot() const
{
    return snapshotLocked();
}

SvdSnapshotPtr SvdService::snapshotLocked() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snapshot;
}

DecodeOutcome SvdService::decode(const QString &peripheral, const QString &reg,
                                 const QString &valueText) const
{
    DecodeOutcome outcome;
    if (m_shutDown.load()) {
        outcome.error = QStringLiteral("SVD 服务已关闭");
        return outcome;
    }
    const SvdSnapshotPtr current = snapshotLocked();
    if (!current || !current->device) {
        outcome.error = QStringLiteral("尚未载入 SVD 文件");
        return outcome;
    }
    return decodeRegister(*current->device, peripheral, reg, valueText);
}

AddressOutcome SvdService::lookupAddress(const QString &addressText) const
{
    AddressOutcome outcome;
    if (m_shutDown.load()) {
        outcome.error = QStringLiteral("SVD 服务已关闭");
        return outcome;
    }
    const SvdSnapshotPtr current = snapshotLocked();
    if (!current || !current->device) {
        outcome.error = QStringLiteral("尚未载入 SVD 文件");
        return outcome;
    }
    return egt::svd::lookupAddress(*current->device, addressText);
}

DiffOutcome SvdService::diff(const QString &peripheral, const QString &reg,
                             const QString &oldText, const QString &newText) const
{
    DiffOutcome outcome;
    if (m_shutDown.load()) {
        outcome.error = QStringLiteral("SVD 服务已关闭");
        return outcome;
    }
    const SvdSnapshotPtr current = snapshotLocked();
    if (!current || !current->device) {
        outcome.error = QStringLiteral("尚未载入 SVD 文件");
        return outcome;
    }
    return compareRegisterValues(*current->device, peripheral, reg, oldText, newText);
}

void SvdService::subscribe(ISvdListener *listener)
{
    if (listener == nullptr || m_shutDown.load()) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (std::find(m_listeners.begin(), m_listeners.end(), listener) == m_listeners.end()) {
        m_listeners.push_back(listener);
    }
}

void SvdService::unsubscribe(ISvdListener *listener)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_listeners.erase(std::remove(m_listeners.begin(), m_listeners.end(), listener),
                      m_listeners.end());
}

void SvdService::shutdown(double timeoutSeconds)
{
    if (m_shutDown.exchange(true)) {
        return;
    }
    ++m_generation; // invalidate outcomes that are still in flight
    m_thread.quit();
    const int timeoutMs = qMax(0, int(timeoutSeconds * 1000.0));
    if (!m_thread.wait(timeoutMs)) {
        qWarning() << "SVD worker did not stop within" << timeoutSeconds
                   << "seconds; waiting for the current read/parse to finish";
        // Do not destroy the worker under a running completion callback.
        m_thread.wait();
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_listeners.clear();
}

void SvdService::publish(SvdSnapshotPtr snapshot)
{
    std::vector<ISvdListener *> listeners;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snapshot = std::move(snapshot);
        listeners = m_listeners;
    }
    const SvdSnapshotPtr published = snapshotLocked();
    for (ISvdListener *listener : listeners) {
        if (listener == nullptr) {
            continue;
        }
        try {
            listener->onSnapshot(published);
        } catch (const std::exception &error) {
            qWarning() << "SVD listener failed:" << error.what();
        } catch (...) {
            qWarning() << "SVD listener failed";
        }
    }
}

void SvdService::handleOutcome(const SvdLoadOutcome &outcome)
{
    if (m_shutDown.load() || outcome.generation != m_generation.load()) {
        return;
    }

    const SvdSnapshotPtr previous = snapshotLocked();
    auto next = std::make_shared<SvdSnapshot>();
    next->revision = previous ? previous->revision + 1 : 1;
    next->state = outcome.ok ? SvdSnapshot::State::Ready : SvdSnapshot::State::Error;
    next->sourcePath = outcome.ok ? outcome.path : (previous ? previous->sourcePath : QString());
    next->error = outcome.ok ? QString() : outcome.error;
    if (next->error.isEmpty() && !outcome.ok) {
        next->error = QStringLiteral("读取或解析 SVD 文件失败");
    }
    next->device = outcome.ok ? outcome.device : (previous ? previous->device : nullptr);
    next->pendingPath.clear();

    if (next->device) {
        qint64 registers = 0;
        qint64 fields = 0;
        for (const Peripheral &peripheral : next->device->peripherals) {
            registers += peripheral.registers.size();
            for (const Register &reg : peripheral.registers) {
                fields += reg.fields.size();
            }
        }
        next->peripheralCount = int(qMin<qint64>(
            next->device->peripherals.size(), std::numeric_limits<int>::max()));
        next->registerCount =
            int(qMin<qint64>(registers, std::numeric_limits<int>::max()));
        next->fieldCount = int(qMin<qint64>(fields, std::numeric_limits<int>::max()));
        next->truncatedArrays = next->device->truncatedArrays;
        next->truncatedArrayCount = next->device->truncatedArrayCount;
    }

    publish(next);
}

} // namespace egt::svd
