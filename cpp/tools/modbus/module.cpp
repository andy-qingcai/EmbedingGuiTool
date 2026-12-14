#include "tools/modbus/module.h"

#include "core/RawSource.h"
#include "core/Settings.h"
#include "platform/ServiceRegistry.h"
#include "platform/ToolModule.h"
#include "tools/modbus/application/service.h"
#include "tools/modbus/infrastructure/rtu_transport.h"
#include "tools/modbus/infrastructure/tcp_transport.h"
#include "tools/modbus/presentation/bridge.h"
#include "tools/modbus/presentation/pane.h"

#include <QCoreApplication>
#include <QPointer>
#include <QWidget>

#include <exception>
#include <memory>

namespace egt {
namespace modbus {
namespace {

constexpr char PaneId[] = "modbus.main";
constexpr char PaneTitle[] = "Modbus";

QString sourceSessionLabel(const egt::SourceSessionInfo &session)
{
    if (session.endpoint.isEmpty()) {
        return session.id;
    }
    return QStringLiteral("%1 @ %2 baud").arg(session.endpoint).arg(session.baudRate);
}

bool attachable(egt::SourceState state)
{
    return state == egt::SourceState::Opening || state == egt::SourceState::Open;
}

/// One pane, one worker, one connection. Activation subscribes to the serial
/// tool's published source (a passive subscription) and creates the service,
/// but opens neither TCP nor a serial port.
class ModbusModule final : public IToolModule {
public:
    ~ModbusModule() override { deactivate(); }

    QString id() const override { return QStringLiteral("modbus"); }
    QString title() const override { return QString::fromUtf8(PaneTitle); }
    QString glyph() const override { return QStringLiteral("MC"); }

    void activate(IToolHost &host) override
    {
        if (m_active) {
            deactivate();
        }
        m_active = true;
        m_host = &host;
        try {
            start(host);
        } catch (...) {
            deactivate();
            throw;
        }
    }

    void deactivate() override
    {
        if (!m_active) {
            return;
        }
        m_active = false;

        if (m_unsubscribe) {
            try {
                m_unsubscribe();
            } catch (...) {
            }
            m_unsubscribe = {};
        }
        if (m_bridge != nullptr) {
            m_bridge->stop();
            QObject::disconnect(m_bridge, nullptr, nullptr, nullptr);
            if (QCoreApplication::instance() == nullptr) {
                delete m_bridge;
            } else {
                m_bridge->deleteLater();
            }
            m_bridge = nullptr;
        }
        if (m_pane) {
            m_pane->detachApi();
            m_pane->detachSettings();
            if (!m_paneAdded && m_pane->parentWidget() == nullptr) {
                delete m_pane;
            }
        }
        if (m_host != nullptr && m_paneAdded) {
            m_host->removePane(QString::fromLatin1(PaneId));
        }
        m_pane = nullptr;
        m_paneAdded = false;

        if (m_service) {
            try {
                m_service->shutdown(3.0);
            } catch (const std::exception &error) {
                if (m_host != nullptr) {
                    m_host->reportError(QStringLiteral("停止 Modbus 服务失败：%1")
                                            .arg(QString::fromUtf8(error.what())));
                }
            } catch (...) {
                if (m_host != nullptr) {
                    m_host->reportError(QStringLiteral("停止 Modbus 服务失败：未知错误"));
                }
            }
        }
        m_service.reset();
        m_link.reset();
        m_source.reset();
        m_settings.reset();
        m_host = nullptr;
    }

private:
    void start(IToolHost &host)
    {
        m_settings = host.services().get<::Settings>();
        if (!m_settings) {
            try {
                m_settings = openSettings(host.workspace());
            } catch (...) {
                m_settings.reset();
            }
        }

        m_source = host.services().get<egt::IRawSource>();
        std::shared_ptr<egt::IRawSource> source = m_source;
        // Created on the GUI thread: the link subscribes once and never opens a
        // session by itself.
        m_link = std::make_shared<RtuLink>(source.get());

        ModbusTransportFactory factory = [link = m_link](
                                             const ModbusConnectionConfig &config)
            -> std::unique_ptr<ModbusTransport> {
            if (config.mode == ModbusMode::Tcp) {
                return std::make_unique<TcpModbusTransport>();
            }
            return std::make_unique<RtuModbusTransport>(link);
        };

        ModbusSessionProvider provider;
        if (source) {
            provider = [source]() {
                QList<ModbusSerialSession> choices;
                for (const egt::SourceSessionInfo &session : source->sourceSessions()) {
                    if (!attachable(session.state)) {
                        continue;
                    }
                    ModbusSerialSession choice;
                    choice.id = session.id;
                    choice.label = sourceSessionLabel(session);
                    choice.baudRate = session.baudRate;
                    choices.append(choice);
                }
                return choices;
            };
        }

        m_service = std::make_unique<ModbusService>(factory, provider);
        m_bridge = new ModbusBridge();
        m_bridge->start();
        m_unsubscribe = m_service->subscribe(m_bridge);

        auto *pane = new ModbusPane(m_service.get(), m_settings.get());
        m_pane = pane;
        QObject::connect(m_bridge, &ModbusBridge::snapshotChanged, pane,
                         &ModbusPane::applySnapshot);
        QObject::connect(m_bridge, &ModbusBridge::logReady, pane, &ModbusPane::applyLog);
        QObject::connect(m_bridge, &ModbusBridge::overflowNotice, pane,
                         &ModbusPane::showOverflow);

        PaneSpec spec;
        spec.id = QString::fromLatin1(PaneId);
        spec.title = title();
        const QPointer<ModbusPane> guarded(pane);
        spec.create = [guarded](QWidget *parent) -> QWidget * {
            if (!guarded) {
                return new QWidget(parent);
            }
            guarded->setParent(parent);
            return guarded.data();
        };
        host.addPane(spec);
        m_paneAdded = true;

        // The subscription is in place: this read covers anything published
        // before the pane was created.
        try {
            pane->applySnapshot(m_service->snapshot());
        } catch (const std::exception &error) {
            host.reportError(QStringLiteral("Modbus：读取当前状态失败：%1")
                                 .arg(QString::fromUtf8(error.what())));
        }
    }

    bool m_active = false;
    IToolHost *m_host = nullptr;
    std::shared_ptr<::Settings> m_settings;
    std::shared_ptr<egt::IRawSource> m_source;
    std::shared_ptr<RtuLink> m_link;
    std::unique_ptr<ModbusService> m_service;
    ModbusBridge *m_bridge = nullptr;
    QPointer<ModbusPane> m_pane;
    bool m_paneAdded = false;
    Unsubscribe m_unsubscribe;
};

} // namespace
} // namespace modbus

std::unique_ptr<IToolModule> createModbusModule()
{
    return std::make_unique<modbus::ModbusModule>();
}

} // namespace egt
