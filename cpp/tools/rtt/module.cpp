#include "module.h"

#include "application/RttFacade.h"
#include "application/RttService.h"
#include "infrastructure/GdbSession.h"
#include "platform/ToolModule.h"
#include "presentation/RttBridge.h"
#include "presentation/RttPane.h"

#include <QCoreApplication>
#include <QDebug>
#include <QObject>
#include <QPointer>
#include <QWidget>

#include <memory>

namespace egt {

namespace {

constexpr char PaneId[] = "rtt.main";
constexpr char PaneTitle[] = "RTT 终端";

/// The RTT terminal tool (one pane, one GDB session at a time).
class RttToolModule final : public IToolModule {
public:
    ~RttToolModule() override { deactivate(); }

    QString id() const override { return QStringLiteral("rtt"); }
    QString title() const override { return QStringLiteral("RTT 终端"); }
    QString glyph() const override { return QStringLiteral("RTT"); }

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
            // A half-built activation (a bridge timer, a subscription, a pane)
            // must not outlive the attempt.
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
        const bool owned = m_ownsApi;
        // Join the worker (owned services) before the bridge goes away: a
        // listener callback already copied out of the service must not enter
        // a deleted object. An injected api's worker belongs to whoever built
        // it, so the bridge is handed to the event loop there.
        detach();
        if (m_bridge != nullptr) {
            m_bridge->stop();
            QObject::disconnect(m_bridge, nullptr, nullptr, nullptr);
            if (owned || QCoreApplication::instance() == nullptr) {
                delete m_bridge;
            } else {
                m_bridge->deleteLater();
            }
            m_bridge = nullptr;
        }
        if (m_pane) {
            m_pane->detachApi();
        }
        if (m_host != nullptr) {
            m_host->removePane(QString::fromLatin1(PaneId));
        }
        m_pane = nullptr;
        m_host = nullptr;
    }

private:
    void start(IToolHost &host)
    {
        if (!m_api) {
            // Deferred: building the service (and its socket adapter) should
            // not happen until the user opens the tool.
            m_api = std::make_unique<rtt::RttService>(std::make_unique<rtt::GdbRttSessionFactory>());
            m_ownsApi = true;
        }
        m_bridge = new rtt::RttBridge();
        m_bridge->start();
        m_unsubscribe = m_api->subscribe(m_bridge);

        host.addPane(PaneSpec{QString::fromLatin1(PaneId), QString::fromLatin1(PaneTitle),
                              [this](QWidget *parent) -> QWidget * {
                                  if (m_pane) {
                                      m_pane->setParent(parent);
                                      return m_pane;
                                  }
                                  auto *pane = new rtt::RttPane(m_api.get(), parent);
                                  m_pane = pane;
                                  QObject::connect(m_bridge, &rtt::RttBridge::dataArrived, pane,
                                                  &rtt::RttPane::applyData);
                                  QObject::connect(m_bridge, &rtt::RttBridge::snapshotChanged, pane,
                                                  &rtt::RttPane::applySnapshot);
                                  QObject::connect(m_bridge, &rtt::RttBridge::statsUpdated, pane,
                                                  &rtt::RttPane::applyStats);
                                  QObject::connect(m_bridge, &rtt::RttBridge::logArrived, pane,
                                                  &rtt::RttPane::applyLog);
                                  QObject::connect(m_bridge, &rtt::RttBridge::overflowNotice, pane,
                                                  &rtt::RttPane::showOverflow);
                                  try {
                                      pane->rebuild();
                                  } catch (const std::exception &error) {
                                      qWarning("rtt: initial read failed: %s", error.what());
                                      if (m_host != nullptr) {
                                          m_host->reportError(QStringLiteral(
                                              "RTT 终端：读取当前状态失败（详见日志）"));
                                      }
                                  }
                                  return pane;
                              }});
    }

    void detach()
    {
        if (!m_api) {
            return;
        }
        try {
            const rtt::RttRequestResult result = m_api->disconnect();
            if (!result && m_host != nullptr) {
                m_host->reportError(
                    QStringLiteral("断开 GDB Server 失败：%1").arg(result.message));
            }
        } catch (const std::exception &error) {
            if (m_host != nullptr) {
                m_host->reportError(
                    QStringLiteral("断开 GDB Server 失败：%1").arg(QString::fromUtf8(error.what())));
            }
        }
        if (!m_ownsApi) {
            return;
        }
        try {
            m_api->shutdown(3000);
        } catch (const std::exception &error) {
            if (m_host != nullptr) {
                m_host->reportError(
                    QStringLiteral("停止 RTT 服务失败：%1").arg(QString::fromUtf8(error.what())));
            }
        } catch (...) {
            if (m_host != nullptr) {
                m_host->reportError(QStringLiteral("停止 RTT 服务失败：未知错误"));
            }
        }
        m_api.reset();
    }

    std::unique_ptr<rtt::RttApi> m_api;
    bool m_ownsApi = false;
    bool m_active = false;
    IToolHost *m_host = nullptr;
    rtt::RttBridge *m_bridge = nullptr;
    QPointer<rtt::RttPane> m_pane;
    rtt::RttUnsubscribe m_unsubscribe;
};

} // namespace

std::unique_ptr<IToolModule> createRttModule()
{
    return std::make_unique<RttToolModule>();
}

} // namespace egt
