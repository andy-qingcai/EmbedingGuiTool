#include "module.h"

#include "application/DebugFacade.h"
#include "application/DebugService.h"
#include "core/Settings.h"
#include "infrastructure/GdbSession.h"
#include "infrastructure/SourceLocator.h"
#include "infrastructure/SymbolSource.h"
#include "platform/ServiceRegistry.h"
#include "platform/ToolModule.h"
#include "presentation/DebugBridge.h"
#include "presentation/DebugPane.h"

#include <QCoreApplication>
#include <QDebug>
#include <QObject>
#include <QPointer>
#include <QWidget>

#include <memory>

namespace egt::debug {

namespace {

constexpr char PaneId[] = "debug.main";
constexpr char PaneTitle[] = "GDB 调试";

/// The GDB debug tool (one pane, one GDB Server session at a time).
class DebugModule final : public IToolModule {
public:
    ~DebugModule() override { deactivate(); }

    QString id() const override { return QStringLiteral("debug"); }
    QString title() const override { return QString::fromUtf8(PaneTitle); }
    QString glyph() const override { return QStringLiteral("调"); }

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
            // A half-built activation (a worker, a bridge, a subscription, a
            // pane) must not outlive the attempt.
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
            m_unsubscribe();
            m_unsubscribe = nullptr;
        }
        // Join the worker before the bridge goes away: a listener callback
        // already copied out of the service must not enter a deleted object.
        detach();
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
        m_settings.reset();
        m_host = nullptr;
    }

private:
    void start(IToolHost &host)
    {
        if (!m_api) {
            m_api = std::make_unique<DebugService>(
                std::make_unique<GdbDebugSessionFactory>(),
                std::make_unique<SymbolSource>(),
                std::make_unique<Addr2LineLocatorFactory>());
        }
        if (!m_settings) {
            m_settings = host.services().get<Settings>();
        }
        if (!m_settings) {
            try {
                m_settings = openSettings(host.workspace());
            } catch (...) {
                m_settings.reset();
            }
        }

        m_bridge = new DebugBridge();
        m_bridge->start();
        m_unsubscribe = m_api->subscribe(m_bridge);

        auto *pane = new DebugPane(m_api.get(), m_settings.get());
        m_pane = pane;
        QObject::connect(m_bridge, &DebugBridge::snapshotChanged, pane,
                         &DebugPane::applySnapshot);
        QObject::connect(m_bridge, &DebugBridge::logArrived, pane, &DebugPane::applyLog);
        QObject::connect(m_bridge, &DebugBridge::overflowNotice, pane, &DebugPane::showOverflow);

        PaneSpec spec;
        spec.id = QString::fromLatin1(PaneId);
        spec.title = title();
        const QPointer<DebugPane> guarded(pane);
        spec.create = [guarded](QWidget *parent) -> QWidget * {
            if (!guarded) {
                return nullptr;
            }
            guarded->setParent(parent);
            return guarded.data();
        };
        host.addPane(spec);

        // The subscription is in place: the pane gets every later change, and
        // this read covers whatever happened before it was created.
        pane->applySnapshot(m_api->snapshot());
    }

    void detach()
    {
        if (!m_api) {
            return;
        }
        try {
            const DebugRequestResult result = m_api->disconnect();
            if (!result && m_host != nullptr) {
                m_host->reportError(
                    QStringLiteral("断开 GDB Server 失败：%1").arg(result.message));
            }
        } catch (const std::exception &error) {
            if (m_host != nullptr) {
                m_host->reportError(QStringLiteral("断开 GDB Server 失败：%1")
                                        .arg(QString::fromUtf8(error.what())));
            }
        }
        try {
            m_api->shutdown(3000);
        } catch (const std::exception &error) {
            if (m_host != nullptr) {
                m_host->reportError(QStringLiteral("停止 GDB 调试服务失败：%1")
                                        .arg(QString::fromUtf8(error.what())));
            }
        } catch (...) {
            if (m_host != nullptr) {
                m_host->reportError(QStringLiteral("停止 GDB 调试服务失败：未知错误"));
            }
        }
        m_api.reset();
    }

    std::unique_ptr<DebugApi> m_api;
    std::shared_ptr<Settings> m_settings;
    bool m_active = false;
    IToolHost *m_host = nullptr;
    DebugBridge *m_bridge = nullptr;
    QPointer<DebugPane> m_pane;
    DebugUnsubscribe m_unsubscribe;
};

} // namespace

} // namespace egt::debug

namespace egt {

std::unique_ptr<IToolModule> createDebugModule()
{
    return std::make_unique<debug::DebugModule>();
}

} // namespace egt
