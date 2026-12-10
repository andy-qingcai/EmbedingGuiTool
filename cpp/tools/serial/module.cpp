#include "tools/serial/module.h"

#include "core/Settings.h"
#include "platform/ServiceRegistry.h"

#include "tools/serial/application/SerialService.h"
#include "tools/serial/presentation/SerialPane.h"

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
                          return pane;
                      }});
    }

    void deactivate() override
    {
        if (m_pane != nullptr) {
            m_pane->shutdown();
        }
        m_pane = nullptr;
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
    QPointer<serial::SerialPane> m_pane;
};

} // namespace

std::unique_ptr<IToolModule> createSerialModule()
{
    return std::make_unique<SerialModule>();
}

} // namespace egt
