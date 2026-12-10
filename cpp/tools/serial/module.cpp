#include "tools/serial/module.h"

#include "core/Settings.h"
#include "platform/ServiceRegistry.h"

#include "tools/serial/application/SerialService.h"
#include "tools/serial/presentation/SerialPane.h"
#include "tools/serial/presentation/SerialSessionPane.h"

#include <QHash>
#include <QPointer>

namespace egt {
namespace {

class SerialModule final : public IToolModule {
public:
    QString id() const override { return QStringLiteral("serial"); }
    QString title() const override { return QStringLiteral("串口调试"); }
    QString glyph() const override { return QStringLiteral("串"); }

    void activate(IToolHost &host) override
    {
        if (m_pane != nullptr) {
            return;
        }
        m_host = &host;
        m_workspace = host.workspace();
        m_settings = host.services().get<Settings>();
        if (!m_settings) {
            m_settings = openSettings(m_workspace);
        }
        m_service = std::make_shared<serial::SerialService>(m_workspace);
        host.services().add<serial::ISerialApi>(
            std::static_pointer_cast<serial::ISerialApi>(m_service));
        host.services().add<IRawSource>(std::static_pointer_cast<IRawSource>(m_service));
        host.addPane({QStringLiteral("serial.main"), QStringLiteral("串口调试"),
                      [this](QWidget *parent) -> QWidget * {
                          auto *pane = new serial::SerialPane(m_service.get(), m_settings.get(),
                                                             m_workspace, parent);
                          m_pane = pane;
                          QObject::connect(pane, &serial::SerialPane::sessionPaneRequested, pane,
                                           [this](const QString &sessionId,
                                                  const serial::SessionSnapshot &snapshot) {
                                               if (m_sessionPanes.contains(sessionId)
                                                   || m_host == nullptr) {
                                                   return;
                                               }
                                               const QString paneId =
                                                   QStringLiteral("serial.session.%1")
                                                       .arg(sessionId);
                                               m_host->addPane(
                                                   {paneId, snapshot.config.displayName(),
                                                    [this, sessionId, snapshot](QWidget *parent)
                                                        -> QWidget * {
                                                        auto *sessionPane =
                                                            new serial::SerialSessionPane(
                                                                m_service.get(), snapshot,
                                                                m_settings.get(), parent);
                                                        sessionPane->setMinimumHeight(220);
                                                        m_sessionPanes.insert(sessionId,
                                                                              sessionPane);
                                                        return sessionPane;
                                                    },
                                                    PaneSpec::Placement::Split});
                                           });
                          QObject::connect(pane, &serial::SerialPane::sessionPaneClosed, pane,
                                           [this](const QString &sessionId) {
                                               m_sessionPanes.remove(sessionId);
                                               if (m_host != nullptr) {
                                                   m_host->removePane(
                                                       QStringLiteral("serial.session.%1")
                                                           .arg(sessionId));
                                               }
                                           });
                          return pane;
                      }});
    }

    void deactivate() override
    {
        if (m_pane != nullptr) {
            m_pane->shutdown();
        }
        for (const QString &sessionId : m_sessionPanes.keys()) {
            if (m_host != nullptr) {
                m_host->removePane(QStringLiteral("serial.session.%1").arg(sessionId));
            }
        }
        m_sessionPanes.clear();
        m_pane = nullptr;
        m_host = nullptr;
    }

    void startDemo() override
    {
        if (m_pane != nullptr) {
            m_pane->startDemo();
        }
    }

private:
    QString m_workspace;
    std::shared_ptr<Settings> m_settings;
    std::shared_ptr<serial::SerialService> m_service;
    IToolHost *m_host = nullptr;
    QPointer<serial::SerialPane> m_pane;
    QHash<QString, QPointer<serial::SerialSessionPane>> m_sessionPanes;
};

} // namespace

std::unique_ptr<IToolModule> createSerialModule()
{
    return std::make_unique<SerialModule>();
}

} // namespace egt
