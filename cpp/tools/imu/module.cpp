#include "tools/imu/module.h"

#include "core/Settings.h"
#include "platform/ServiceRegistry.h"
#include "platform/ToolModule.h"
#include "tools/imu/application/Dtos.h"
#include "tools/imu/application/Service.h"
#include "tools/imu/infrastructure/SerialSourceTransport.h"
#include "tools/imu/infrastructure/Simulator.h"
#include "tools/imu/presentation/Bridge.h"
#include "tools/imu/presentation/Pane.h"

#include <QDir>
#include <QPointer>
#include <QWidget>

#include <exception>
#include <utility>

namespace egt {
namespace {

namespace application = imu::application;
namespace infrastructure = imu::infrastructure;
namespace presentation = imu::presentation;

using application::ImuSnapshot;

class ImuModule final : public IToolModule {
public:
    ~ImuModule() override { deactivate(); }

    QString id() const override { return QStringLiteral("imu"); }
    QString title() const override { return QStringLiteral("IMU 调试"); }
    QString glyph() const override { return QStringLiteral("姿"); }

    void activate(IToolHost &host) override
    {
        if (m_active) {
            deactivate();
        }
        m_host = &host;
        m_source = host.services().get<IRawSource>();
        m_settings = host.services().get<Settings>();

        std::unique_ptr<application::ImuSourcePort> serial;
        if (m_source != nullptr) {
            serial = std::make_unique<infrastructure::SerialSourceTransport>(m_source.get());
        } else {
            host.log(QStringLiteral("IMU 调试：串口服务不可用，仅可使用内置模拟器"));
        }
        std::unique_ptr<application::SimulatorPort> simulatorPort(
            new infrastructure::ImuSimulator());
        m_service = std::make_unique<application::ImuService>(
            std::move(serial), std::move(simulatorPort));

        m_bridge = new presentation::ImuBridge();
        QObject::connect(m_bridge, &presentation::ImuBridge::snapshotChanged, m_bridge,
                [this](const ImuSnapshot &snapshot) {
                    if (m_pane) {
                        m_pane->applySnapshot(snapshot);
                    }
                });
        QObject::connect(m_bridge, &presentation::ImuBridge::outcomeReady, m_bridge,
                [this](const application::CommandOutcome &outcome) {
                    if (m_pane) {
                        m_pane->applyOutcome(outcome);
                    }
                });
        QObject::connect(m_bridge, &presentation::ImuBridge::logLine, m_bridge,
                [this](const QString &line) {
                    if (m_pane) {
                        m_pane->appendLog(line);
                    }
                });
        QObject::connect(m_bridge, &presentation::ImuBridge::overflowNotice, m_bridge,
                [this](int dropped) {
                    if (m_pane) {
                        m_pane->showOverflow(dropped);
                    }
                });
        m_bridge->start();
        m_unsubscribe = m_service->subscribe(m_bridge);

        m_active = true;
        host.addPane({QStringLiteral("imu.main"), title(),
                      [this](QWidget *parent) -> QWidget * {
                          auto *pane = new presentation::ImuPane(m_service.get(),
                                                                 m_settings.get(), parent);
                          m_pane = pane;
                          return pane;
                      }});

        // Subscribe first, read second: the pane starts with whatever state the
        // service already holds. This opens no port and starts no simulator.
        if (m_pane) {
            try {
                m_pane->applySnapshot(m_service->snapshot());
            } catch (const std::exception &error) {
                host.reportError(QStringLiteral("IMU 调试：读取初始状态失败：%1")
                                     .arg(QString::fromUtf8(error.what())));
            } catch (...) {
                host.reportError(QStringLiteral("IMU 调试：读取初始状态失败"));
            }
        }
    }

    void deactivate() override
    {
        if (!m_active) {
            return;
        }
        m_active = false;
        if (m_unsubscribe) {
            m_unsubscribe();
            m_unsubscribe = {};
        }
        if (m_bridge != nullptr) {
            m_bridge->stop();
            delete m_bridge;
            m_bridge = nullptr;
        }
        if (m_service) {
            try {
                m_service->shutdown();
            } catch (...) {
            }
            m_service.reset();
        }
        if (m_host != nullptr) {
            m_host->removePane(QStringLiteral("imu.main"));
        }
        m_pane = nullptr;
        m_host = nullptr;
        m_source.reset();
        m_settings.reset();
    }

    void startDemo() override
    {
        if (m_pane) {
            m_pane->startSimulatorDemo();
        }
    }

private:
    bool m_active = false;
    IToolHost *m_host = nullptr;
    std::shared_ptr<IRawSource> m_source;
    std::shared_ptr<Settings> m_settings;
    std::unique_ptr<application::ImuService> m_service;
    presentation::ImuBridge *m_bridge = nullptr;
    QPointer<presentation::ImuPane> m_pane;
    application::Unsubscribe m_unsubscribe;
};

} // namespace

std::unique_ptr<IToolModule> createImuModule()
{
    return std::make_unique<ImuModule>();
}

} // namespace egt
