#pragma once

#include "platform/ToolModule.h"
#include "tools/firmware/presentation/pane.h"

#include <QPointer>
#include <QString>

#include <memory>

namespace egt::firmware {

class FirmwareBridge;
class IFirmwareApi;

/// One data source, one pane: the workbench's ELF / map inspector.
///
/// `activate` starts the worker service (which opens no file), docks the pane
/// and subscribes the bridge. `deactivate` unsubscribes, stops the bridge,
/// removes and deletes the pane (unless the host already deleted it), and shuts
/// the service down. A second activation on a module constructed with an
/// injected api builds a fresh default service, because a shut-down service is
/// not restartable.
class FirmwareModule final : public IToolModule {
public:
    FirmwareModule();
    explicit FirmwareModule(std::unique_ptr<IFirmwareApi> api);
    ~FirmwareModule() override;

    QString id() const override;
    QString title() const override;

    void activate(IToolHost &host) override;
    void deactivate() override;

    FirmwarePane *pane() const { return m_pane.data(); }
    FirmwareBridge *bridge() const { return m_bridge.get(); }

    static QString paneId();

private:
    void start(IToolHost &host);

    std::unique_ptr<IFirmwareApi> m_api;
    std::unique_ptr<FirmwareBridge> m_bridge;
    QPointer<FirmwarePane> m_pane;
    IToolHost *m_host = nullptr;
    bool m_active = false;
};

} // namespace egt::firmware

namespace egt {

/// Create the firmware-analysis tool for the composition root.
std::unique_ptr<IToolModule> createFirmwareModule();

} // namespace egt
