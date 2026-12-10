#include "tools/hci/application/HciService.h"

#include "tools/hci/application/HciMessages.h"

#include <QDebug>

#include <utility>

namespace egt::hci {

HciService::HciService(std::shared_ptr<HciFilePort> filePort, HciRuntimeOptions options)
    : m_runtime(std::make_unique<HciRuntime>(std::move(filePort), options))
{
}

HciService::~HciService()
{
    shutdown(3.0);
}

bool HciService::isShutDown() const
{
    std::lock_guard<std::mutex> lock(m_lifecycleMutex);
    return m_shutDown;
}

bool HciService::load(const QString &path, QString *error)
{
    if (error != nullptr) {
        error->clear();
    }
    if (isShutDown()) {
        if (error != nullptr) {
            *error = messages::serviceClosed();
        }
        return false;
    }
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty()) {
        if (error != nullptr) {
            *error = messages::filePathRequired();
        }
        return false;
    }
    m_runtime->postLoad(trimmed);
    return true;
}

bool HciService::loadFolder(const QString &directory, QString *error)
{
    if (error != nullptr) {
        error->clear();
    }
    if (isShutDown()) {
        if (error != nullptr) {
            *error = messages::serviceClosed();
        }
        return false;
    }
    const QString trimmed = directory.trimmed();
    if (trimmed.isEmpty()) {
        if (error != nullptr) {
            *error = QStringLiteral("文件夹路径不能为空");
        }
        return false;
    }
    m_runtime->postLoadFolder(trimmed);
    return true;
}

bool HciService::setFilter(const HciFilter &filter, QString *error)
{
    if (error != nullptr) {
        error->clear();
    }
    if (isShutDown()) {
        if (error != nullptr) {
            *error = messages::serviceClosed();
        }
        return false;
    }
    if (!validateHciFilter(filter, error)) {
        return false;
    }
    m_runtime->postFilter(trimmedHciFilter(filter));
    return true;
}

HciSnapshotPtr HciService::snapshot() const
{
    return m_runtime->snapshot();
}

HciRecordResult HciService::record(int index) const
{
    return m_runtime->record(index);
}

void HciService::subscribe(HciListener *listener)
{
    m_runtime->addListener(listener);
    if (isShutDown()) {
        // shutdown won the race: undo the registration (it dropped every listener).
        m_runtime->removeListener(listener);
    }
}

void HciService::unsubscribe(HciListener *listener)
{
    m_runtime->removeListener(listener);
}

void HciService::shutdown(double timeoutSeconds)
{
    bool firstCall = false;
    {
        std::lock_guard<std::mutex> lock(m_lifecycleMutex);
        firstCall = !m_shutDown;
        m_shutDown = true;
    }
    if (!firstCall) {
        return;
    }
    const bool ended = m_runtime->stop(timeoutSeconds);
    m_runtime->dropListeners();
    if (!ended) {
        qWarning() << messages::workerBusy(timeoutSeconds);
    }
}

} // namespace egt::hci
