#include "tools/ppk2/module.h"

#include "platform/ToolModule.h"
#include "tools/ppk2/application/facade.h"
#include "tools/ppk2/application/service.h"
#include "tools/ppk2/infrastructure/gateway.h"
#include "tools/ppk2/infrastructure/npz_capture.h"
#include "tools/ppk2/infrastructure/qserial_port.h"
#include "tools/ppk2/presentation/bridge.h"
#include "tools/ppk2/presentation/view.h"

#include <QDebug>
#include <QDir>
#include <QWidget>

#include <stdexcept>

namespace egt {

namespace {

const QString kPaneId = QStringLiteral("ppk2.main");
const QString kPaneTitle = QStringLiteral("功耗分析 (PPK2)");

} // namespace

class Ppk2Module : public IToolModule {
public:
    QString id() const override { return QStringLiteral("ppk2"); }
    QString title() const override { return kPaneTitle; }
    QString glyph() const override { return QStringLiteral("⚡"); }

    void activate(IToolHost &host) override
    {
        if (m_active) {
            deactivate();
        }
        m_active = true;
        m_host = &host;

        const QString sessions = QDir(host.workspace()).filePath(QStringLiteral("sessions"));
        auto service = std::make_shared<ppk2::application::Ppk2Service>(
            std::make_unique<ppk2::infrastructure::Ppk2Gateway>(
                ppk2::infrastructure::makeQSerialPortFactory()),
            std::make_unique<ppk2::infrastructure::NpzCaptureRepository>(sessions));
        m_service = service;

        m_bridge = std::make_shared<ppk2::presentation::ProbeBridge>();
        QObject::connect(m_bridge.get(), &ppk2::presentation::ProbeBridge::samplesReady, m_bridge.get(),
                [this](const ppk2::application::SampleBatch &batch) {
                    if (m_pane) {
                        m_pane->applyBatch(batch);
                    }
                });
        QObject::connect(m_bridge.get(), &ppk2::presentation::ProbeBridge::snapshotChanged, m_bridge.get(),
                [this](const ppk2::application::ProbeSnapshot &snapshot) {
                    if (m_pane) {
                        m_pane->applySnapshot(snapshot);
                    }
                });
        QObject::connect(m_bridge.get(), &ppk2::presentation::ProbeBridge::statsUpdated, m_bridge.get(),
                [this](const ppk2::application::ProbeSnapshot &snapshot) {
                    if (m_pane) {
                        m_pane->applyStats(snapshot);
                    }
                });
        QObject::connect(m_bridge.get(), &ppk2::presentation::ProbeBridge::overflowNotice, m_bridge.get(),
                [this](int dropped) {
                    if (m_pane) {
                        m_pane->showOverflow(dropped);
                    }
                });
        m_bridge->start();
        m_unsubscribe = service->subscribe(
            std::static_pointer_cast<ppk2::application::ProbeListener>(m_bridge));

        PaneSpec spec;
        spec.id = kPaneId;
        spec.title = kPaneTitle;
        spec.create = [this](QWidget *parent) -> QWidget * {
            auto *pane = new ppk2::presentation::Ppk2ToolPane(m_service, {}, {}, parent);
            m_pane = pane;
            return pane;
        };
        host.addPane(spec);

        // Populate the pane with the current state. This does not enumerate ports
        // (discovery is an explicit user action) and opens no hardware.
        if (m_pane) {
            try {
                m_pane->applySnapshot(service->snapshot());
            } catch (const std::exception &error) {
                qWarning().noquote()
                    << QStringLiteral("PPK2: initial snapshot failed: %1")
                           .arg(QString::fromUtf8(error.what()));
            }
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
            m_unsubscribe = {};
        }
        if (m_bridge) {
            m_bridge->stop();
            m_bridge.reset();
        }
        if (m_service) {
            try {
                const auto snapshot = m_service->snapshot();
                if (snapshot.dutPower) {
                    const bool powerOffFirst = ppk2::presentation::defaultConfirmer(
                        QStringLiteral("关闭 PPK2 工具确认"),
                        QStringLiteral("PPK2（端口 %1）的 DUT 供电处于接通状态，"
                                       "关闭工具不会切断这路供电。\n是否先给被测设备断电？"
                                       "（选「No」= 保持供电）")
                            .arg(snapshot.port.value_or(QStringLiteral("未知端口"))));
                    if (powerOffFirst) {
                        m_service->setDutPower(false);
                    }
                } else if (snapshot.dutPowerMayPersist) {
                    ppk2::presentation::defaultNotifier(
                        QStringLiteral("PPK2 被测设备可能仍带电"),
                        QStringLiteral("PPK2 的连接已断开，但无法确认它已停止向被测设备供电："
                                       "断电命令未能送达，或连接在供电接通时结束。\n"
                                       "关闭串口不会切断这路供电。需要断电，请重新打开 PPK2 工具，"
                                       "连接后执行「DUT 断电」。"));
                }
            } catch (const std::exception &error) {
                const QString text = QString::fromUtf8(error.what());
                qWarning().noquote()
                    << QStringLiteral("PPK2: power-off before leaving failed: %1").arg(text);
                if (m_host) {
                    m_host->reportError(
                        QStringLiteral("PPK2：断电命令未能排队（被测设备可能仍带电）：%1")
                            .arg(text));
                }
            }
            try {
                m_service->disconnectProbe();
            } catch (const std::exception &error) {
                const QString text = QString::fromUtf8(error.what());
                qWarning().noquote()
                    << QStringLiteral("PPK2: disconnect on deactivation failed: %1").arg(text);
                if (m_host) {
                    m_host->reportError(QStringLiteral("断开 PPK2 失败：%1").arg(text));
                }
            }
            // The composition root normally owns shutdown; this module has no
            // other owner in the current shell wiring, so it stops its worker.
            m_service->shutdown(3.0);
            m_service.reset();
        }
        m_pane = nullptr;
        m_host = nullptr;
    }

private:
    bool m_active = false;
    IToolHost *m_host = nullptr;
    std::shared_ptr<ppk2::application::Ppk2Service> m_service;
    std::shared_ptr<ppk2::presentation::ProbeBridge> m_bridge;
    ppk2::presentation::Ppk2ToolPane *m_pane = nullptr;
    ppk2::application::Unsubscribe m_unsubscribe;
};

std::unique_ptr<IToolModule> createPpk2Module()
{
    return std::make_unique<Ppk2Module>();
}

} // namespace egt
