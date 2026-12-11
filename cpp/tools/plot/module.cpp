#include "tools/plot/module.h"

#include "core/Settings.h"
#include "platform/RecordHighlighter.h"
#include "tools/plot/infrastructure/NetworkSource.h"
#include "platform/ServiceRegistry.h"

#include "tools/plot/PlotPane.h"

#include <QPointer>

namespace egt {
namespace {

class PlotModule final : public IToolModule {
public:
    QString id() const override { return QStringLiteral("plot"); }
    QString title() const override { return QStringLiteral("绘图"); }
    QString glyph() const override { return QStringLiteral("图"); }

    void activate(IToolHost &host) override
    {
        if (m_pane != nullptr) {
            return;
        }
        m_source = host.services().get<IRawSource>();
        m_networkSource = std::make_shared<plot::NetworkSource>();
        m_settings = host.services().get<Settings>();
        m_highlighter = host.services().get<IRecordHighlighter>();
        host.addPane({QStringLiteral("plot.main"), QStringLiteral("绘图（性能）"),
                      [this](QWidget *parent) -> QWidget * {
                          auto *pane = new PlotPane(m_source.get(), m_networkSource.get(),
                                                    m_settings.get(), parent);
                          pane->setRecordHighlighter(m_highlighter.get());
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
    std::shared_ptr<plot::NetworkSource> m_networkSource;
    std::shared_ptr<IRecordHighlighter> m_highlighter;
    std::shared_ptr<Settings> m_settings;
    QPointer<PlotPane> m_pane;
};

} // namespace

std::unique_ptr<IToolModule> createPlotModule()
{
    return std::make_unique<PlotModule>();
}

} // namespace egt
