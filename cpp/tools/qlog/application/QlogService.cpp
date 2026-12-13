#include "tools/qlog/application/QlogService.h"

#include "tools/qlog/application/QlogMessages.h"

#include <QDebug>

#include <utility>

namespace egt::qlog {

QlogService::QlogService(std::shared_ptr<QlogFilePort> filePort,
                         std::shared_ptr<QlogDictionaryPort> dictionaryPort,
                         QlogRuntimeOptions options)
    : m_runtime(std::make_unique<QlogRuntime>(std::move(filePort),
                                              std::move(dictionaryPort), options))
{
}

QlogService::~QlogService()
{
    shutdown(3.0);
}

bool QlogService::isShutDown() const
{
    std::lock_guard<std::mutex> lock(m_lifecycleMutex);
    return m_shutDown;
}

bool QlogService::open(const QString &elfPath, const QString &dictionaryJsonPath,
                       const QString &streamPath, const ProtocolConfig &config,
                       QString *error)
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
    const QString elf = elfPath.trimmed();
    const QString json = dictionaryJsonPath.trimmed();
    const QString stream = streamPath.trimmed();
    if (elf.isEmpty() && json.isEmpty()) {
        if (error != nullptr) {
            *error = messages::dictionarySourceRequired();
        }
        return false;
    }
    const QString configProblem = configError(config);
    if (!configProblem.isEmpty()) {
        if (error != nullptr) {
            *error = messages::configInvalid(configProblem);
        }
        return false;
    }
    m_runtime->postOpen(elf, json, stream, config);
    return true;
}

bool QlogService::setFilter(const QlogFilter &filter, QString *error)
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
    if (!validateQlogFilter(filter, error)) {
        return false;
    }
    m_runtime->postFilter(trimmedQlogFilter(filter));
    return true;
}

bool QlogService::exportDictionary(const QString &path, QString *error)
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
            *error = messages::exportPathRequired();
        }
        return false;
    }
    m_runtime->postExportDictionary(trimmed);
    return true;
}

QlogSnapshotPtr QlogService::snapshot() const
{
    return m_runtime->snapshot();
}

void QlogService::subscribe(QlogListener *listener)
{
    m_runtime->addListener(listener);
    if (isShutDown()) {
        // shutdown won the race: undo the registration (it dropped everyone).
        m_runtime->removeListener(listener);
    }
}

void QlogService::unsubscribe(QlogListener *listener)
{
    m_runtime->removeListener(listener);
}

void QlogService::shutdown(double timeoutSeconds)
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

} // namespace egt::qlog
