#include "tools/heatmap/module.h"

#include "core/Settings.h"
#include "platform/ServiceRegistry.h"

#include "tools/heatmap/HeatmapPane.h"

#include <QPointer>

namespace egt {
namespace {

class HeatmapModule final : public IToolModule {
public:
    QString id() const override { return QStringLiteral("heatmap"); }
    QString title() const override { return QStringLiteral("热图"); }
    QString glyph() const override { return QStringLiteral("热"); }

    void activate(IToolHost &host) override
    {
        if (m_pane != nullptr) {
            return;
        }
        m_source = host.services().get<IRawSource>();
        m_settings = host.services().get<Settings>();
        host.addPane({QStringLiteral("heatmap.main"), QStringLiteral("热图（性能）"),
                      [this](QWidget *parent) -> QWidget * {
                          auto *pane = new HeatmapPane(m_source.get(), m_settings.get(), parent);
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
    std::shared_ptr<IRawSource> m_source;
    std::shared_ptr<Settings> m_settings;
    QPointer<HeatmapPane> m_pane;
};

} // namespace

std::unique_ptr<IToolModule> createHeatmapModule()
{
    return std::make_unique<HeatmapModule>();
}

} // namespace egt
