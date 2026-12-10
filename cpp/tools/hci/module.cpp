#include "tools/hci/module.h"

#include "tools/hci/application/HciService.h"
#include "tools/hci/infrastructure/FileSource.h"
#include "tools/hci/presentation/HciBridge.h"
#include "tools/hci/presentation/HciPane.h"

#include <QDebug>
#include <QPointer>

#include <memory>

namespace egt {
namespace {

const QString kPaneId = QStringLiteral("hci.main");
const QString kPaneTitle = QStringLiteral("HCI 日志");

/// The HCI-log tool: one log at a time, one pane.
///
/// The module talks to the worker only through the HciApi facade and the
/// IToolHost - never to infrastructure. activate() creates the pane and its
/// bridge but opens no file: reading a log is only ever triggered by the user
/// pressing "打开日志…".
class HciModule final : public IToolModule {
public:
    HciModule()
        : m_service(std::make_unique<hci::HciService>(std::make_shared<hci::FileSource>()))
    {
    }

    ~HciModule() override { deactivate(); }

    QString id() const override { return QStringLiteral("hci"); }
    QString title() const override { return kPaneTitle; }
    QString glyph() const override { return QStringLiteral("H"); }

    void activate(IToolHost &host) override
    {
        if (m_active) {
            deactivate();
        }
        if (m_closed) {
            m_service = std::make_unique<hci::HciService>(std::make_shared<hci::FileSource>());
            m_closed = false;
        }
        m_active = true;
        m_host = &host;
        try {
            m_bridge = new hci::HciBridge();
            hci::HciBridge *bridge = m_bridge;
            bridge->setSnapshotHandler([this](const hci::HciSnapshotPtr &snapshot) {
                if (m_pane != nullptr) {
                    try {
                        m_pane->applySnapshot(snapshot);
                    } catch (...) {
                        qWarning() << "hci module: applying a snapshot failed";
                    }
                }
            });
            bridge->setProgressHandler([this](const hci::HciSnapshotPtr &snapshot) {
                if (m_pane != nullptr) {
                    try {
                        m_pane->applyProgress(snapshot);
                    } catch (...) {
                        qWarning() << "hci module: applying progress failed";
                    }
                }
            });
            bridge->setOverflowHandler([this](int dropped) {
                if (m_pane != nullptr) {
                    try {
                        m_pane->showOverflow(dropped);
                    } catch (...) {
                        qWarning() << "hci module: showing an overflow failed";
                    }
                }
            });
            bridge->start();
            m_bridge = bridge;
            m_service->subscribe(m_bridge);

            m_pane = new hci::HciPane(m_service.get());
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
            // Show what the service already holds (it may have been read before).
            m_pane->applySnapshot(m_service->snapshot());
        } catch (...) {
            // Whatever was started (a bridge, a subscription, a pane) is taken
            // down again: a failed activation must not leave a timer running on
            // a listener nobody owns until the app quits.
            deactivate();
            host.reportError(QStringLiteral("HCI 日志：启动失败"));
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
        if (m_pane != nullptr) {
            m_pane->deleteLater();
            m_pane = nullptr;
        }
        if (!m_closed && m_service != nullptr) {
            m_closed = true;
            m_service->shutdown(3.0);
        }
        m_host = nullptr;
    }

private:
    std::unique_ptr<hci::HciService> m_service;
    hci::HciBridge *m_bridge = nullptr;
    QPointer<hci::HciPane> m_pane;
    IToolHost *m_host = nullptr;
    bool m_active = false;
    bool m_closed = false;
};

} // namespace

std::unique_ptr<IToolModule> createHciModule()
{
    return std::make_unique<HciModule>();
}

} // namespace egt
