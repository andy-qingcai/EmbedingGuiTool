#include "tools/blebridge/module.h"

#include "core/Settings.h"
#include "platform/ServiceRegistry.h"

#include "tools/blebridge/application/BleBridgeService.h"
#include "tools/blebridge/infrastructure/SerialSourceTransport.h"
#include "tools/blebridge/presentation/BleBridgeBridge.h"
#include "tools/blebridge/presentation/BleBridgePane.h"

#include <QDebug>
#include <QPointer>

#include <memory>

namespace egt {
namespace blebridge {
namespace {

const QString kPaneId = QStringLiteral("blebridge.main");
const QString kPaneTitle = QStringLiteral("BLE 桥");

/// The BLE-bridge tool: one pane, one serial session at a time.
///
/// The module resolves the published `IRawSource` (serial tool) and the
/// Settings service, then builds the transport adapter, the worker-backed
/// service, the GUI bridge and the pane. activate() opens no port and
/// subscribes to nothing: a session is only attached, opened or closed after
/// the user presses a button.
class BleBridgeModule final : public IToolModule {
public:
    ~BleBridgeModule() override { deactivate(); }

    QString id() const override { return QStringLiteral("blebridge"); }
    QString title() const override { return kPaneTitle; }
    QString glyph() const override { return QStringLiteral("B"); }

    void activate(IToolHost &host) override
    {
        if (m_active) {
            deactivate();
        }
        m_active = true;
        m_host = &host;
        try {
            m_source = host.services().get<IRawSource>();
            m_settings = host.services().get<Settings>();
            if (m_settings == nullptr) {
                m_settings = openSettings(host.workspace());
            }
            if (m_closed || m_service == nullptr) {
                auto transport = std::make_shared<SerialSourceTransport>(m_source.get());
                m_service = std::make_unique<BleBridgeService>(transport);
                m_closed = false;
            }

            m_bridge = new BleBridgeBridge();
            m_bridge->setSnapshotHandler([this](const BleBridgeSnapshotPtr &snapshot) {
                if (m_pane == nullptr) {
                    return;
                }
                try {
                    m_pane->applySnapshot(snapshot);
                } catch (...) {
                    qWarning() << "blebridge module: applying a snapshot failed";
                }
            });
            m_bridge->setOverflowHandler([this](int dropped) {
                if (m_pane == nullptr) {
                    return;
                }
                try {
                    m_pane->showOverflow(dropped);
                } catch (...) {
                    qWarning() << "blebridge module: showing an overflow failed";
                }
            });
            m_bridge->start();
            m_service->addListener(m_bridge);

            m_pane = new BleBridgePane(m_service.get(), m_settings.get());
            host.addPane(PaneSpec{
                kPaneId,
                kPaneTitle,
                [this](QWidget *parent) -> QWidget * {
                    if (m_pane == nullptr) {
                        return nullptr;
                    }
                    m_pane->setParent(parent);
                    return m_pane.data();
                },
            });
            // Show what the service already holds (a previous activation may
            // have left a detached but populated snapshot).
            m_pane->applySnapshot(m_service->snapshot());
        } catch (...) {
            // Whatever was started (a bridge, a subscription, a pane) is taken
            // down again: a failed activation must not leave a timer running on
            // a listener nobody owns until the app quits.
            deactivate();
            host.reportError(QStringLiteral("BLE 桥：启动失败"));
        }
    }

    void deactivate() override
    {
        m_active = false;
        if (m_bridge != nullptr) {
            if (m_service != nullptr) {
                m_service->removeListener(m_bridge);
            }
            m_bridge->stop();
            delete m_bridge;
            m_bridge = nullptr;
        }
        if (m_host != nullptr) {
            m_host->removePane(kPaneId);
        }
        m_pane = nullptr;
        if (!m_closed && m_service != nullptr) {
            m_closed = true;
            m_service->shutdown(3.0);
        }
        m_source.reset();
        m_settings.reset();
        m_host = nullptr;
    }

private:
    std::shared_ptr<IRawSource> m_source;
    std::shared_ptr<Settings> m_settings;
    std::unique_ptr<BleBridgeService> m_service;
    BleBridgeBridge *m_bridge = nullptr;
    QPointer<BleBridgePane> m_pane;
    IToolHost *m_host = nullptr;
    bool m_active = false;
    bool m_closed = false;
};

} // namespace
} // namespace blebridge

std::unique_ptr<IToolModule> createBleBridgeModule()
{
    return std::make_unique<blebridge::BleBridgeModule>();
}

} // namespace egt
