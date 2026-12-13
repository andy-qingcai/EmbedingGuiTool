#include "tools/tsprof/module.h"

#include "core/Settings.h"
#include "platform/ServiceRegistry.h"
#include "tools/tsprof/application/facade.h"
#include "tools/tsprof/composition.h"
#include "tools/tsprof/presentation/bridge.h"
#include "tools/tsprof/presentation/pane.h"

#include <QDebug>
#include <QPointer>

#include <exception>
#include <memory>

namespace egt::tsprof {

/// The timestamp-trace tool: one file at a time, one pane.
///
/// The module talks to the worker only through the ITsprofApi facade and the
/// IToolHost - never to infrastructure. activate() creates the pane and its
/// bridge but opens no file: decoding is only ever triggered by the user
/// pressing "打开 .tstr…".
class TsprofModule final : public egt::IToolModule {
public:
    TsprofModule() = default;
    ~TsprofModule() override { deactivate(); }

    QString id() const override { return QStringLiteral("tsprof"); }
    QString title() const override { return QString::fromUtf8(kToolTitle); }
    QString glyph() const override { return QStringLiteral("时"); }

    void activate(egt::IToolHost &host) override
    {
        if (m_active) {
            deactivate();
        }
        m_active = true;
        m_host = &host;
        try {
            start(host);
        } catch (...) {
            // A half-started activation (service thread, bridge, subscription)
            // must not outlive the failure.
            deactivate();
            host.reportError(QStringLiteral("时间戳剖析：启动失败"));
        }
    }

    void deactivate() override
    {
        if (!m_active && !m_api) {
            return;
        }
        m_active = false;

        if (m_api && m_bridge) {
            m_api->unsubscribe(m_bridge.get());
        }
        if (m_bridge) {
            m_bridge->stop();
            if (m_pane) {
                QObject::disconnect(m_bridge.get(), nullptr, m_pane.data(), nullptr);
            }
            m_bridge.reset();
        }

        egt::IToolHost *host = m_host;
        m_host = nullptr;
        if (m_pane) {
            if (host) {
                host->removePane(QString::fromUtf8(kPaneId));
            }
            // The host may have deleted it in removePane; QPointer tells us.
            if (m_pane) {
                delete m_pane.data();
            }
            m_pane = nullptr;
        }

        if (m_api) {
            try {
                m_api->shutdown(3.0);
            } catch (const std::exception &exc) {
                if (host) {
                    host->reportError(
                        QStringLiteral("停止时间戳剖析服务失败：%1").arg(QString::fromUtf8(exc.what())));
                }
            } catch (...) {
                if (host) {
                    host->reportError(QStringLiteral("停止时间戳剖析服务失败"));
                }
            }
            m_api.reset();
        }
    }

private:
    void start(egt::IToolHost &host)
    {
        if (!m_api) {
            m_api = createDefaultApi();
        }

        const std::shared_ptr<Settings> settings = host.services().get<Settings>();
        auto *pane = new TsprofPane(*m_api, settings.get());
        m_pane = pane;

        auto bridge = std::make_unique<TsprofBridge>();
        QObject::connect(bridge.get(), &TsprofBridge::snapshotReady, pane,
                         &TsprofPane::applySnapshot);
        QObject::connect(bridge.get(), &TsprofBridge::snapshotsDropped, pane,
                         &TsprofPane::onSnapshotsDropped);
        m_api->subscribe(bridge.get());
        m_bridge = std::move(bridge);

        egt::PaneSpec spec;
        spec.id = QString::fromUtf8(kPaneId);
        spec.title = QString::fromUtf8(kToolTitle);
        const QPointer<TsprofPane> guarded(pane);
        spec.create = [guarded](QWidget *parent) -> QWidget * {
            if (!guarded) {
                return nullptr;
            }
            guarded->setParent(parent);
            return guarded.data();
        };
        host.addPane(spec);

        // The subscription is already in place: whatever arrives between the
        // subscribe and this read is either in the snapshot or queued for the
        // pane.
        try {
            pane->applySnapshot(m_api->snapshot());
        } catch (const std::exception &exc) {
            host.reportError(QStringLiteral("时间戳剖析：读取当前状态失败：%1")
                                 .arg(QString::fromUtf8(exc.what())));
        } catch (...) {
            host.reportError(QStringLiteral("时间戳剖析：读取当前状态失败"));
        }
    }

    std::unique_ptr<ITsprofApi> m_api;
    std::unique_ptr<TsprofBridge> m_bridge;
    QPointer<TsprofPane> m_pane;
    egt::IToolHost *m_host = nullptr;
    bool m_active = false;
};

} // namespace egt::tsprof

namespace egt {

std::unique_ptr<IToolModule> createTsprofModule()
{
    return std::make_unique<tsprof::TsprofModule>();
}

} // namespace egt
