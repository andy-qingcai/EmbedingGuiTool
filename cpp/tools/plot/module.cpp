#include "tools/plot/module.h"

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
        host.addPane({QStringLiteral("plot.main"), QStringLiteral("绘图（性能）"),
                      [this](QWidget *parent) -> QWidget * {
                          auto *pane = new PlotPane(parent);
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
    QPointer<PlotPane> m_pane;
};

} // namespace

std::unique_ptr<IToolModule> createPlotModule()
{
    return std::make_unique<PlotModule>();
}

} // namespace egt
