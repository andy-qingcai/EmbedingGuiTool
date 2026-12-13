#include "tools/svd/module.h"

#include "core/Settings.h"

#include "platform/ServiceRegistry.h"

#include "tools/svd/application/SvdService.h"
#include "tools/svd/infrastructure/FileLoader.h"
#include "tools/svd/presentation/SvdPane.h"

#include <QPointer>

#include <exception>
#include <memory>

namespace egt::svd {

const QString kPaneId = QStringLiteral("svd.main");
const QString kToolTitle = QStringLiteral("SVD 寄存器");

class SvdModule final : public IToolModule {
public:
    ~SvdModule() override { deactivate(); }

    QString id() const override { return QStringLiteral("svd"); }
    QString title() const override { return kToolTitle; }
    QString glyph() const override { return QStringLiteral("寄"); }

    void activate(IToolHost &host) override
    {
        if (m_active) {
            deactivate();
        }

        try {
            m_settings = host.services().get<::Settings>();
            if (!m_settings) {
                m_settings = openSettings(host.workspace());
            }
            m_api = std::make_unique<SvdService>(std::make_unique<SvdFileLoader>());
            m_host = &host;
            m_active = true;

            PaneSpec spec;
            spec.id = kPaneId;
            spec.title = kToolTitle;
            spec.create = [this](QWidget *parent) -> QWidget * {
                if (!m_active || !m_api) {
                    return nullptr;
                }
                if (m_pane) {
                    if (m_pane->parentWidget() != parent) {
                        m_pane->setParent(parent);
                    }
                    return m_pane.data();
                }
                auto *pane = new SvdPane(*m_api, m_settings.get(), parent);
                m_pane = pane;
                m_api->subscribe(pane);
                pane->applySnapshot(m_api->snapshot());
                return pane;
            };
            host.addPane(spec);
        } catch (const std::exception &error) {
            const QString message =
                QStringLiteral("SVD 寄存器：启动失败：%1").arg(QString::fromUtf8(error.what()));
            deactivate();
            host.reportError(message);
        } catch (...) {
            deactivate();
            host.reportError(QStringLiteral("SVD 寄存器：启动失败"));
        }
    }

    void deactivate() override
    {
        if (!m_active && !m_api) {
            return;
        }
        m_active = false;

        if (m_api && m_pane) {
            m_api->unsubscribe(m_pane.data());
        }
        IToolHost *host = m_host;
        m_host = nullptr;
        if (host != nullptr) {
            host->removePane(kPaneId);
        }
        if (m_pane) {
            delete m_pane.data();
            m_pane = nullptr;
        }
        if (m_api) {
            try {
                m_api->shutdown(3.0);
            } catch (const std::exception &error) {
                if (host != nullptr) {
                    host->reportError(QStringLiteral("停止 SVD 服务失败：%1")
                                          .arg(QString::fromUtf8(error.what())));
                }
            } catch (...) {
                if (host != nullptr) {
                    host->reportError(QStringLiteral("停止 SVD 服务失败"));
                }
            }
            m_api.reset();
        }
        m_settings.reset();
    }

private:
    bool m_active = false;
    IToolHost *m_host = nullptr;
    std::shared_ptr<::Settings> m_settings;
    std::unique_ptr<SvdService> m_api;
    QPointer<SvdPane> m_pane;
};

} // namespace egt::svd

namespace egt {

std::unique_ptr<IToolModule> createSvdModule()
{
    return std::make_unique<svd::SvdModule>();
}

} // namespace egt
