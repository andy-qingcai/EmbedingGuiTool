#include "tools/bus/module.h"

#include "core/Settings.h"
#include "platform/ServiceRegistry.h"
#include "tools/bus/application/BusService.h"
#include "tools/bus/infrastructure/CsvFileReader.h"
#include "tools/bus/presentation/BusBridge.h"
#include "tools/bus/presentation/BusPane.h"

#include <QDebug>
#include <QObject>
#include <QPointer>

#include <memory>

namespace egt {
namespace {

const QString kPaneId = QStringLiteral("bus.main");
const QString kPaneTitle = QStringLiteral("总线分析");

/// The bus-analysis tool: one capture file at a time, one pane.
///
/// The module talks to the worker only through the IBusApi facade and the
/// IToolHost - never to infrastructure. activate() creates the pane and its
/// bridge but opens no file: reading a CSV/VCD is only ever triggered by the
/// user pressing "打开文件…", and decoding only by "解码".
class BusModule final : public IToolModule {
public:
    BusModule() { makeService(); }

    ~BusModule() override { deactivate(); }

    QString id() const override { return QStringLiteral("bus"); }
    QString title() const override { return kPaneTitle; }
    QString glyph() const override { return QStringLiteral("总"); }

    void activate(IToolHost &host) override
    {
        if (m_active) {
            deactivate();
        }
        if (m_closed) {
            makeService();
        }
        m_active = true;
        m_host = &host;
        try {
            m_bridge = new bus::BusBridge();
            bus::BusBridge *bridge = m_bridge;
            QObject::connect(bridge, &bus::BusBridge::snapshotReady, bridge,
                             [this](const bus::BusSnapshotPtr &snapshot) {
                                 if (m_pane != nullptr) {
                                     try {
                                         m_pane->applySnapshot(snapshot);
                                     } catch (...) {
                                         qWarning() << "bus module: applying a snapshot failed";
                                     }
                                 }
                             });
            QObject::connect(bridge, &bus::BusBridge::snapshotsDropped, bridge,
                             [this](int dropped) {
                                 if (m_pane != nullptr) {
                                     try {
                                         m_pane->onSnapshotsDropped(dropped);
                                     } catch (...) {
                                         qWarning() << "bus module: showing an overflow failed";
                                     }
                                 }
                             });
            bridge->start();
            m_service->subscribe(bridge);

            if (host.services().has<Settings>()) {
                m_settings = host.services().get<Settings>();
            }
            m_pane = new bus::BusPane(*m_service, m_settings.get());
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
            // Show what the service already holds (an earlier activation may
            // have loaded a file before the pane was re-created).
            m_pane->applySnapshot(m_service->snapshot());
        } catch (...) {
            // Whatever was started (a bridge, a subscription, a pane) is taken
            // down again: a failed activation must not leave a timer running on
            // a listener nobody owns until the app quits.
            deactivate();
            host.reportError(QStringLiteral("总线分析：启动失败"));
        }
    }

    void deactivate() override
    {
        m_active = false;
        if (m_bridge != nullptr) {
            if (m_service != nullptr) {
                m_service->unsubscribe(m_bridge);
            }
            m_bridge->stop();
            delete m_bridge;
            m_bridge = nullptr;
        }
        IToolHost *host = m_host;
        m_host = nullptr;
        if (m_pane != nullptr) {
            if (host != nullptr) {
                host->removePane(kPaneId);
            }
            if (m_pane != nullptr) {
                delete m_pane.data();
            }
            m_pane = nullptr;
        }
        if (m_service != nullptr) {
            try {
                m_service->shutdown(3.0);
            } catch (const std::exception &error) {
                if (host != nullptr) {
                    host->reportError(QStringLiteral("停止总线分析服务失败：%1")
                                          .arg(QString::fromUtf8(error.what())));
                }
            } catch (...) {
                if (host != nullptr) {
                    host->reportError(QStringLiteral("停止总线分析服务失败"));
                }
            }
            m_service.reset();
            m_closed = true;
        }
    }

private:
    void makeService()
    {
        m_service = std::make_unique<bus::BusService>(std::make_shared<bus::CsvFileReader>());
        m_closed = false;
    }

    std::unique_ptr<bus::BusService> m_service;
    std::shared_ptr<Settings> m_settings;
    bus::BusBridge *m_bridge = nullptr;
    QPointer<bus::BusPane> m_pane;
    IToolHost *m_host = nullptr;
    bool m_active = false;
    bool m_closed = false;
};

} // namespace

std::unique_ptr<IToolModule> createBusModule()
{
    return std::make_unique<BusModule>();
}

} // namespace egt
