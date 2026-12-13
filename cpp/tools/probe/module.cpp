#include "tools/probe/module.h"

#include "core/Settings.h"
#include "platform/ServiceRegistry.h"
#include "tools/probe/application/ProbeService.h"
#include "tools/probe/infrastructure/QProcessProbeRuntime.h"
#include "tools/probe/presentation/ProbeBridge.h"
#include "tools/probe/presentation/ProbePane.h"

#include <QCoreApplication>
#include <QPointer>
#include <QWidget>

#include <exception>
#include <memory>

namespace egt::probe {

namespace {

constexpr char PaneId[] = "probe.main";
constexpr char PaneTitle[] = "调试探针";

/// The debug-probe tool (one pane, one external GDB Server, one flash action).
class ProbeModule final : public IToolModule {
public:
    ~ProbeModule() override { deactivate(); }

    QString id() const override { return QStringLiteral("probe"); }
    QString title() const override { return QString::fromUtf8(PaneTitle); }
    QString glyph() const override { return QStringLiteral("探"); }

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

        if (m_api) {
            if (m_bridge != nullptr) {
                m_api->unsubscribe(m_bridge);
            }
            try {
                m_api->shutdown(3000);
            } catch (const std::exception &error) {
                if (m_host != nullptr) {
                    m_host->reportError(QStringLiteral("停止调试探针服务失败：%1")
                                            .arg(QString::fromUtf8(error.what())));
                }
            } catch (...) {
                if (m_host != nullptr) {
                    m_host->reportError(QStringLiteral("停止调试探针服务失败：未知错误"));
                }
            }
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
        }
        if (m_host != nullptr) {
            m_host->removePane(QString::fromLatin1(PaneId));
        }
        m_pane = nullptr;
        m_api.reset();
        m_settings.reset();
        m_host = nullptr;
    }

private:
    void start(IToolHost &host)
    {
        if (!m_api) {
            auto runtime = std::make_shared<QProcessProbeRuntime>();
            m_api = std::make_unique<ProbeService>(std::move(runtime), host.workspace());
        }
        if (!m_settings) {
            m_settings = host.services().get<::Settings>();
        }
        if (!m_settings) {
            try {
                m_settings = openSettings(host.workspace());
            } catch (...) {
                m_settings.reset();
            }
        }

        m_bridge = new ProbeBridge();
        m_bridge->start();
        m_api->subscribe(m_bridge);

        auto *pane = new ProbePane(m_api.get(), m_settings.get());
        m_pane = pane;
        QObject::connect(m_bridge, &ProbeBridge::snapshotChanged, pane,
                         &ProbePane::applySnapshot);
        QObject::connect(m_bridge, &ProbeBridge::logArrived, pane, &ProbePane::applyLog);
        QObject::connect(m_bridge, &ProbeBridge::overflowNotice, pane,
                         &ProbePane::showOverflow);

        PaneSpec spec;
        spec.id = QString::fromLatin1(PaneId);
        spec.title = title();
        const QPointer<ProbePane> guarded(pane);
        spec.create = [guarded](QWidget *parent) -> QWidget * {
            if (!guarded) {
                return nullptr;
            }
            guarded->setParent(parent);
            return guarded.data();
        };
        host.addPane(spec);

        // The subscription is in place: this read covers earlier changes.
        pane->applySnapshot(m_api->snapshot());
    }

    bool m_active = false;
    IToolHost *m_host = nullptr;
    std::shared_ptr<::Settings> m_settings;
    std::unique_ptr<ProbeService> m_api;
    ProbeBridge *m_bridge = nullptr;
    QPointer<ProbePane> m_pane;
};

} // namespace

} // namespace egt::probe

namespace egt {

std::unique_ptr<IToolModule> createProbeModule()
{
    return std::make_unique<probe::ProbeModule>();
}

} // namespace egt
