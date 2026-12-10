#include "tools/autotest/module.h"

#include "platform/ServiceRegistry.h"

#include "tools/autotest/application/Dtos.h"
#include "tools/autotest/application/Service.h"
#include "tools/autotest/infrastructure/ReportWriter.h"
#include "tools/autotest/infrastructure/SerialSourceAdapter.h"
#include "tools/autotest/presentation/Bridge.h"
#include "tools/autotest/presentation/Pane.h"

#include <QDir>
#include <QPointer>

#include <memory>

namespace egt {
namespace {

class AutotestModule final : public IToolModule {
public:
    ~AutotestModule() override { deactivate(); }

    QString id() const override { return QStringLiteral("autotest"); }
    QString title() const override { return QStringLiteral("产测自动化"); }
    QString glyph() const override { return QStringLiteral("产"); }

    void activate(IToolHost &host) override
    {
        if (m_active) {
            deactivate();
        }
        m_service.reset();
        m_adapter.reset();
        std::shared_ptr<IRawSource> source = host.services().get<IRawSource>();
        if (!source) {
            host.reportError(QStringLiteral("产测自动化：串口服务不可用"));
            return;
        }
        m_adapter = std::make_unique<autotest::SerialSourceAdapter>(
            source.get(), QStringLiteral("产测自动化"));
        const QString sessionsRoot = QDir(host.workspace()).filePath(QStringLiteral("sessions"));
        m_service = std::make_unique<autotest::AutotestService>(
            m_adapter.get(), [sessionsRoot]() {
                return std::make_unique<autotest::ReportWriter>(sessionsRoot);
            });

        m_bridge = new autotest::AutotestBridge();
        QObject::connect(m_bridge, &autotest::AutotestBridge::snapshotChanged, m_bridge,
                [this](const autotest::RunSnapshot &snapshot) {
                    if (m_pane) {
                        m_pane->applySnapshot(snapshot);
                    }
                });
        QObject::connect(m_bridge, &autotest::AutotestBridge::resultReady, m_bridge,
                [this](const autotest::StepResult &result) {
                    if (m_pane) {
                        m_pane->applyResult(result);
                    }
                });
        QObject::connect(m_bridge, &autotest::AutotestBridge::transcriptReady, m_bridge,
                [this](const autotest::TranscriptEntry &entry) {
                    if (m_pane) {
                        m_pane->applyTranscript(entry);
                    }
                });
        QObject::connect(m_bridge, &autotest::AutotestBridge::overflowNotice, m_bridge,
                [this](int dropped) {
                    if (m_pane) {
                        m_pane->showOverflow(dropped);
                    }
                });
        m_bridge->start();
        m_unsubscribe = m_service->subscribe(m_bridge);

        host.addPane({QStringLiteral("autotest.main"), title(),
                      [this](QWidget *parent) -> QWidget * {
                          auto *pane = new autotest::AutotestPane(m_service.get(), parent);
                          m_pane = pane;
                          return pane;
                      }});
        // Subscribe first, read second: whatever happened in between is in the
        // snapshot or still queued for the pane.
        if (m_pane) {
            try {
                m_pane->applySnapshot(m_service->snapshot());
                for (const autotest::StepResult &result : m_service->results()) {
                    m_pane->applyResult(result);
                }
            } catch (const std::exception &error) {
                host.reportError(QStringLiteral("产测自动化：读取当前状态失败：%1")
                                     .arg(QString::fromStdString(error.what())));
            }
        }
        m_active = true;
    }

    void deactivate() override
    {
        if (!m_active) {
            return;
        }
        m_active = false;
        if (m_unsubscribe) {
            m_unsubscribe();
            m_unsubscribe = {};
        }
        if (m_bridge != nullptr) {
            m_bridge->stop();
            delete m_bridge;
            m_bridge = nullptr;
        }
        if (m_service) {
            try {
                m_service->detach(true);
            } catch (...) {
            }
            try {
                m_service->shutdown();
            } catch (...) {
            }
        }
        if (m_adapter) {
            m_adapter->shutdown();
        }
        m_pane = nullptr;
    }

private:
    bool m_active = false;
    std::unique_ptr<autotest::SerialSourceAdapter> m_adapter;
    std::unique_ptr<autotest::AutotestService> m_service;
    autotest::AutotestBridge *m_bridge = nullptr;
    autotest::Unsubscribe m_unsubscribe;
    QPointer<autotest::AutotestPane> m_pane;
};

} // namespace

std::unique_ptr<IToolModule> createAutotestModule()
{
    return std::make_unique<AutotestModule>();
}

} // namespace egt
