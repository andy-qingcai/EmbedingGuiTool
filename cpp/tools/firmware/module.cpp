#include "tools/firmware/module.h"

#include "tools/firmware/application/facade.h"
#include "tools/firmware/composition.h"
#include "tools/firmware/presentation/bridge.h"

#include <QObject>

#include <exception>

namespace egt::firmware {

FirmwareModule::FirmwareModule() = default;

FirmwareModule::FirmwareModule(std::unique_ptr<IFirmwareApi> api)
    : m_api(std::move(api))
{
}

FirmwareModule::~FirmwareModule()
{
    deactivate();
}

QString FirmwareModule::id() const
{
    return QStringLiteral("firmware");
}

QString FirmwareModule::title() const
{
    return QStringLiteral("固件分析");
}

QString FirmwareModule::paneId()
{
    return QStringLiteral("firmware.main");
}

void FirmwareModule::activate(IToolHost &host)
{
    if (m_active) {
        deactivate();
    }
    m_active = true;
    m_host = &host;
    try {
        start(host);
    } catch (...) {
        // A half-started activation (service thread, bridge, subscription)
        // must not outlive the failure.
        deactivate();
        throw;
    }
}

void FirmwareModule::start(IToolHost &host)
{
    if (!m_api) {
        m_api = createDefaultApi();
    }

    auto bridge = std::make_unique<FirmwareBridge>();
    m_bridge = std::move(bridge);
    auto *pane = new FirmwarePane(*m_api);
    m_pane = pane;
    // Connect before subscribing: the worker may publish its first snapshot
    // as soon as the subscription exists.
    QObject::connect(m_bridge.get(),
                     &FirmwareBridge::snapshotReady,
                     pane,
                     &FirmwarePane::applySnapshot);
    QObject::connect(m_bridge.get(),
                     &FirmwareBridge::snapshotsDropped,
                     pane,
                     &FirmwarePane::onSnapshotsDropped);
    m_api->subscribe(m_bridge.get());

    PaneSpec spec;
    spec.id = paneId();
    spec.title = title();
    const QPointer<FirmwarePane> guarded(pane);
    spec.create = [guarded](QWidget *parent) -> QWidget * {
        if (!guarded) {
            return nullptr;
        }
        guarded->setParent(parent);
        return guarded.data();
    };
    host.addPane(spec);

    // The subscription is already in place: whatever arrives between the
    // subscribe and this read is either in the snapshot or queued for the pane.
    try {
        pane->applySnapshot(m_api->snapshot());
    } catch (const std::exception &exc) {
        host.reportError(QStringLiteral("固件分析：读取当前状态失败：%1")
                             .arg(QString::fromUtf8(exc.what())));
    } catch (...) {
        host.reportError(QStringLiteral("固件分析：读取当前状态失败"));
    }
}

void FirmwareModule::deactivate()
{
    if (!m_active && !m_api) {
        return;
    }
    m_active = false;

    if (m_api && m_bridge) {
        m_api->unsubscribe(m_bridge.get());
    }
    if (m_bridge) {
        m_bridge->stop();
        if (m_pane) {
            QObject::disconnect(m_bridge.get(), nullptr, m_pane.data(), nullptr);
        }
        m_bridge.reset();
    }

    IToolHost *host = m_host;
    m_host = nullptr;
    if (m_pane) {
        if (host) {
            host->removePane(paneId());
        }
        // The host may have deleted it in removePane; QPointer tells us.
        if (m_pane) {
            delete m_pane.data();
        }
        m_pane = nullptr;
    }

    if (m_api) {
        try {
            m_api->shutdown(3.0);
        } catch (const std::exception &exc) {
            if (host) {
                host->reportError(
                    QStringLiteral("停止固件分析服务失败：%1").arg(QString::fromUtf8(exc.what())));
            }
        } catch (...) {
            if (host) {
                host->reportError(QStringLiteral("停止固件分析服务失败"));
            }
        }
        m_api.reset();
    }
}

} // namespace egt::firmware

namespace egt {

std::unique_ptr<IToolModule> createFirmwareModule()
{
    return std::make_unique<firmware::FirmwareModule>();
}

} // namespace egt
