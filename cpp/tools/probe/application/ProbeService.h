#pragma once

#include "tools/probe/application/Dtos.h"
#include "tools/probe/application/Ports.h"
#include "tools/probe/application/ProbeApi.h"

#include <QString>
#include <QVector>

#include <memory>
#include <mutex>

namespace egt::probe {

/// The probe application service: validates a configuration, composes the
/// command and forwards it to the process runtime.
///
/// One instance per tool activation. The runtime listener is this object; it
/// forwards to the registered `ProbeListener`s after releasing the mutex, so a
/// listener may call `snapshot()` freely. The service is not restartable after
/// `shutdown`.
class ProbeService final : public ProbeApi, public ProbeRuntimeListener {
public:
    ProbeService(std::shared_ptr<ProbeRuntimePort> runtime, QString workspaceRoot);
    ~ProbeService() override;

    ProbeService(const ProbeService &) = delete;
    ProbeService &operator=(const ProbeService &) = delete;

    void startServer(const ProbeConfig &config) override;
    void stopServer() override;
    void flash(const ProbeConfig &config) override;

    ProbeSnapshot snapshot() const override;
    void subscribe(ProbeListener *listener) override;
    void unsubscribe(ProbeListener *listener) override;

    void shutdown(int timeoutMs = 3000) override;

    /// Called by the runtime on the runtime's thread.
    void onRuntimeEvent(const ProbeRuntimeEvent &event) override;

private:
    QString ensureLogDirectory();
    void publish();
    void log(const QString &level, const QString &message);

    std::shared_ptr<ProbeRuntimePort> m_runtime;
    QString m_workspaceRoot;

    mutable std::mutex m_mutex;
    ProbeSnapshot m_snapshot;
    QVector<ProbeListener *> m_listeners;
    QString m_logDirectory;
    bool m_expectServerStop = false;
    bool m_shutDown = false;
};

} // namespace egt::probe
