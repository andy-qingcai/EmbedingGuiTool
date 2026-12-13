#pragma once

#include "tools/qlog/application/QlogApi.h"
#include "tools/qlog/application/QlogRuntime.h"

#include <memory>
#include <mutex>

namespace egt::qlog {

/// The QuickLog application facade: synchronous checks, command posting,
/// shutdown. Implements QlogApi and owns the worker runtime.
///
/// `snapshot` is safe from any thread. `shutdown` stops the worker and drops
/// every listener; it is idempotent, and the service is not restartable
/// afterwards.
class QlogService : public QlogApi {
public:
    QlogService(std::shared_ptr<QlogFilePort> filePort,
                std::shared_ptr<QlogDictionaryPort> dictionaryPort,
                QlogRuntimeOptions options = {});
    ~QlogService() override;

    QlogService(const QlogService &) = delete;
    QlogService &operator=(const QlogService &) = delete;

    bool open(const QString &elfPath, const QString &dictionaryJsonPath,
              const QString &streamPath, const ProtocolConfig &config,
              QString *error) override;
    bool setFilter(const QlogFilter &filter, QString *error) override;
    bool exportDictionary(const QString &path, QString *error) override;
    QlogSnapshotPtr snapshot() const override;
    void subscribe(QlogListener *listener) override;
    void unsubscribe(QlogListener *listener) override;
    void shutdown(double timeoutSeconds = 3.0) override;

private:
    bool isShutDown() const;

    mutable std::mutex m_lifecycleMutex;
    bool m_shutDown = false;
    std::unique_ptr<QlogRuntime> m_runtime;
};

} // namespace egt::qlog
