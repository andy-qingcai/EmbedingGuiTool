#pragma once

#include "tools/hci/application/HciApi.h"
#include "tools/hci/application/HciRuntime.h"

#include <memory>
#include <mutex>

namespace egt::hci {

/// The HCI-log application facade: synchronous checks, command posting,
/// shutdown. Implements HciApi; owns the worker runtime.
///
/// `snapshot` and `record` are safe from any thread; `record` decodes one
/// packet and blocks only for that. `shutdown` stops the worker and drops
/// every listener. It is idempotent; the service is not restartable afterwards.
class HciService : public HciApi {
public:
    explicit HciService(std::shared_ptr<HciFilePort> filePort,
                        HciRuntimeOptions options = {});
    ~HciService() override;

    HciService(const HciService &) = delete;
    HciService &operator=(const HciService &) = delete;

    bool load(const QString &path, QString *error) override;
    bool loadFolder(const QString &directory, QString *error) override;
    bool setFilter(const HciFilter &filter, QString *error) override;
    HciSnapshotPtr snapshot() const override;
    HciRecordResult record(int index) const override;
    void subscribe(HciListener *listener) override;
    void unsubscribe(HciListener *listener) override;
    void shutdown(double timeoutSeconds = 3.0) override;

private:
    bool isShutDown() const;

    mutable std::mutex m_lifecycleMutex;
    bool m_shutDown = false;
    std::unique_ptr<HciRuntime> m_runtime;
};

} // namespace egt::hci
