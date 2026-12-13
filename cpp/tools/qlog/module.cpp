#include "tools/qlog/module.h"

#include "core/Settings.h"
#include "platform/ServiceRegistry.h"
#include "tools/qlog/application/QlogService.h"
#include "tools/qlog/infrastructure/DictionaryLoader.h"
#include "tools/qlog/infrastructure/FileSource.h"
#include "tools/qlog/presentation/QlogBridge.h"
#include "tools/qlog/presentation/QlogPane.h"

#include <QDebug>
#include <QPointer>

#include <memory>

namespace egt {
namespace {

const QString kPaneId = QStringLiteral("qlog.main");
const QString kPaneTitle = QStringLiteral("QuickLog");

/// The QuickLog tool: one stream at a time, one pane.
///
/// The module talks to the worker only through the QlogApi facade and the
/// IToolHost - never to infrastructure. activate() creates the pane and its
/// bridge but opens no file: decoding is only ever triggered by the user
/// pressing "打开并解码".
class QlogModule final : public IToolModule {
public:
    QlogModule() { makeService(); }

    ~QlogModule() override { deactivate(); }

    QString id() const override { return QStringLiteral("qlog"); }
    QString title() const override { return kPaneTitle; }
    QString glyph() const override { return QStringLiteral("Q"); }

    void activate(IToolHost &host) override
    {
        if (m_active) {
            deactivate();
        }
        if (m_closed) {
            makeService();
        }
        m_active = true;
        m_host = &host;
        try {
            m_bridge = new qlog::QlogBridge();
            qlog::QlogBridge *bridge = m_bridge;
            bridge->setSnapshotHandler([this](const qlog::QlogSnapshotPtr &snapshot) {
                if (m_pane != nullptr) {
                    try {
                        m_pane->applySnapshot(snapshot);
                    } catch (...) {
                        qWarning() << "qlog module: applying a snapshot failed";
                    }
                }
            });
            bridge->setProgressHandler([this](const qlog::QlogSnapshotPtr &snapshot) {
                if (m_pane != nullptr) {
                    try {
                        m_pane->applyProgress(snapshot);
                    } catch (...) {
                        qWarning() << "qlog module: applying progress failed";
                    }
                }
            });
            bridge->setOverflowHandler([this](int dropped) {
                if (m_pane != nullptr) {
                    try {
                        m_pane->showOverflow(dropped);
                    } catch (...) {
                        qWarning() << "qlog module: showing an overflow failed";
                    }
                }
            });
            bridge->start();
            m_service->subscribe(m_bridge);

            std::shared_ptr<Settings> settings;
            if (host.services().has<Settings>()) {
                settings = host.services().get<Settings>();
            }
            m_pane = new qlog::QlogPane(m_service.get(), nullptr, {}, settings);
            host.addPane(PaneSpec{
                kPaneId,
                kPaneTitle,
                [this](QWidget *parent) -> QWidget * {
                    if (m_pane == nullptr) {
                        return nullptr;
                    }
                    m_pane->setParent(parent);
                    return m_pane.data();
                },
            });
            // Show what the service already holds (an earlier activation may
            // have decoded something before the pane was re-created).
            m_pane->applySnapshot(m_service->snapshot());
        } catch (...) {
            // Whatever was started (a bridge, a subscription, a pane) is taken
            // down again: a failed activation must not leave a timer running on
            // a listener nobody owns until the app quits.
            deactivate();
            host.reportError(QStringLiteral("QuickLog：启动失败"));
        }
    }

    void deactivate() override
    {
        m_active = false;
        if (m_bridge != nullptr) {
            if (m_service != nullptr) {
                m_service->unsubscribe(m_bridge);
            }
            m_bridge->stop();
            delete m_bridge;
            m_bridge = nullptr;
        }
        IToolHost *host = m_host;
        m_host = nullptr;
        if (m_pane != nullptr) {
            if (host != nullptr) {
                host->removePane(kPaneId);
            }
            if (m_pane != nullptr) {
                delete m_pane.data();
            }
            m_pane = nullptr;
        }
        if (m_service != nullptr) {
            try {
                m_service->shutdown(3.0);
            } catch (const std::exception &error) {
                if (host != nullptr) {
                    host->reportError(QStringLiteral("停止 QuickLog 服务失败：%1")
                                          .arg(QString::fromUtf8(error.what())));
                }
            } catch (...) {
                if (host != nullptr) {
                    host->reportError(QStringLiteral("停止 QuickLog 服务失败"));
                }
            }
            m_service.reset();
            m_closed = true;
        }
    }

private:
    void makeService()
    {
        m_service = std::make_unique<qlog::QlogService>(
            std::make_shared<qlog::FileSource>(),
            std::make_shared<qlog::DictionaryLoader>());
        m_closed = false;
    }

    std::unique_ptr<qlog::QlogService> m_service;
    qlog::QlogBridge *m_bridge = nullptr;
    QPointer<qlog::QlogPane> m_pane;
    IToolHost *m_host = nullptr;
    bool m_active = false;
    bool m_closed = false;
};

} // namespace

std::unique_ptr<IToolModule> createQlogModule()
{
    return std::make_unique<QlogModule>();
}

} // namespace egt
