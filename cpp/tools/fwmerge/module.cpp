#include "tools/fwmerge/module.h"

#include "core/Settings.h"
#include "platform/ServiceRegistry.h"
#include "tools/fwmerge/application/facade.h"
#include "tools/fwmerge/composition.h"
#include "tools/fwmerge/presentation/pane.h"

#include <QObject>

#include <exception>

namespace egt::fwmerge {

FwmergeModule::FwmergeModule() = default;

FwmergeModule::FwmergeModule(std::unique_ptr<IFwmergeApi> api)
    : m_api(std::move(api))
{
}

FwmergeModule::~FwmergeModule()
{
    deactivate();
}

QString FwmergeModule::id() const
{
    return QStringLiteral("fwmerge");
}

QString FwmergeModule::title() const
{
    return QStringLiteral("固件合并");
}

QString FwmergeModule::glyph() const
{
    return QStringLiteral("合");
}

QString FwmergeModule::paneId()
{
    return QStringLiteral("fwmerge.main");
}

void FwmergeModule::activate(IToolHost &host)
{
    if (m_active) {
        deactivate();
    }
    m_active = true;
    m_host = &host;
    try {
        start(host);
    } catch (...) {
        // A half-started activation (a pane without its subscription) must not
        // outlive the failure.
        deactivate();
        throw;
    }
}

void FwmergeModule::start(IToolHost &host)
{
    if (!m_api) {
        m_api = createDefaultApi();
    }

    std::shared_ptr<Settings> settings;
    if (host.services().has<Settings>()) {
        settings = host.services().get<Settings>();
    }

    auto *pane = new FwmergePane(*m_api, FwmergePickers{}, settings);
    m_pane = pane;

    PaneSpec spec;
    spec.id = paneId();
    spec.title = title();
    const QPointer<FwmergePane> guarded(pane);
    spec.create = [guarded](QWidget *parent) -> QWidget * {
        if (!guarded) {
            return nullptr;
        }
        guarded->setParent(parent);
        return guarded.data();
    };
    host.addPane(spec);
}

void FwmergeModule::deactivate()
{
    if (!m_active && !m_pane) {
        return;
    }
    m_active = false;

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
}

} // namespace egt::fwmerge

namespace egt {

std::unique_ptr<IToolModule> createFwmergeModule()
{
    return std::make_unique<fwmerge::FwmergeModule>();
}

} // namespace egt
