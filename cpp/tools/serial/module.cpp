#include "tools/serial/module.h"

#include "core/Settings.h"
#include "platform/RecordHighlighter.h"
#include "platform/ServiceRegistry.h"
#include "platform/StreamPause.h"

#include "tools/serial/application/SerialService.h"
#include "tools/serial/presentation/SerialPane.h"
#include "tools/serial/presentation/SerialSessionPane.h"

#include <QHash>
#include <QPointer>

namespace egt {
namespace {

/// Per-session analysis pause shared with consumers. GUI-thread only.
class StreamPauseController final : public IStreamPauseController {
public:
    void setPaused(const QString &sessionId, bool paused) override
    {
        if (sessionId.isEmpty() || m_paused.value(sessionId, false) == paused) {
            return;
        }
        m_paused.insert(sessionId, paused);
        for (IStreamPauseListener *listener : m_listeners) {
            if (listener != nullptr) {
                listener->onStreamPaused(sessionId, paused);
            }
        }
    }

    bool isPaused(const QString &sessionId) const override
    {
        return m_paused.value(sessionId, false);
    }

    void addListener(IStreamPauseListener *listener) override
    {
        if (listener != nullptr && !m_listeners.contains(listener)) {
            m_listeners.append(listener);
        }
    }

    void removeListener(IStreamPauseListener *listener) override
    {
        m_listeners.removeAll(listener);
    }

    void clear() { m_paused.clear(); }

private:
    QHash<QString, bool> m_paused;
    QList<IStreamPauseListener *> m_listeners;
};

/// Routes a plot hover (session id + timestamp) to the session's visible text
/// pane. The map is GUI-thread only; a closed pane is dropped by QPointer.
class SerialHighlightRouter final : public IRecordHighlighter {
public:
    void addView(const QString &sessionId, serial::SerialSessionPane *pane)
    {
        if (!sessionId.isEmpty() && pane != nullptr) {
            m_views.insert(sessionId, pane);
        }
    }

    void removeView(const QString &sessionId)
    {
        m_views.remove(sessionId);
    }

    void clearViews() { m_views.clear(); }

    bool highlightAt(const QString &sessionId, qint64 timestampNs) override
    {
        const QPointer<serial::SerialSessionPane> pane = m_views.value(sessionId);
        return !pane.isNull() && pane->highlightAt(timestampNs);
    }

    void clearHighlight(const QString &sessionId) override
    {
        const QPointer<serial::SerialSessionPane> pane = m_views.value(sessionId);
        if (!pane.isNull()) {
            pane->clearHighlight();
        }
    }

private:
    QHash<QString, QPointer<serial::SerialSessionPane>> m_views;
};

class SerialModule final : public IToolModule {
public:
    QString id() const override { return QStringLiteral("serial"); }
    QString title() const override { return QStringLiteral("串口调试"); }
    QString glyph() const override { return QStringLiteral("串"); }

    void activate(IToolHost &host) override
    {
        if (m_pane != nullptr) {
            return;
        }
        m_host = &host;
        m_workspace = host.workspace();
        m_settings = host.services().get<Settings>();
        if (!m_settings) {
            m_settings = openSettings(m_workspace);
        }
        m_service = std::make_shared<serial::SerialService>(m_workspace);
        host.services().add<serial::ISerialApi>(
            std::static_pointer_cast<serial::ISerialApi>(m_service));
        host.services().add<IRawSource>(std::static_pointer_cast<IRawSource>(m_service));
        m_highlighter = std::make_shared<SerialHighlightRouter>();
        host.services().add<IRecordHighlighter>(
            std::static_pointer_cast<IRecordHighlighter>(m_highlighter));
        m_pauseController = std::make_shared<StreamPauseController>();
        host.services().add<IStreamPauseController>(
            std::static_pointer_cast<IStreamPauseController>(m_pauseController));
        host.addPane({QStringLiteral("serial.main"), QStringLiteral("串口调试"),
                      [this](QWidget *parent) -> QWidget * {
                          auto *pane = new serial::SerialPane(m_service.get(), m_settings.get(),
                                                             m_workspace, parent);
                          m_pane = pane;
                          QObject::connect(pane, &serial::SerialPane::sessionPaneRequested, pane,
                                           [this](const QString &sessionId,
                                                  const serial::SessionSnapshot &snapshot) {
                                               const auto existing =
                                                   m_sessionPanes.constFind(sessionId);
                                               if (m_host == nullptr
                                                   || (existing != m_sessionPanes.cend()
                                                       && !existing.value().isNull())) {
                                                   return;
                                               }
                                               const QString paneId =
                                                   QStringLiteral("serial.session.%1")
                                                       .arg(sessionId);
                                               m_host->addPane(
                                                   {paneId, snapshot.config.displayName(),
                                                    [this, sessionId, snapshot](QWidget *parent)
                                                        -> QWidget * {
                                                        auto *sessionPane =
                                                            new serial::SerialSessionPane(
                                                                m_service.get(), snapshot,
                                                                m_pauseController.get(),
                                                                m_settings.get(), parent);
                                                        sessionPane->setMinimumHeight(340);
                                                        m_sessionPanes.insert(sessionId,
                                                                              sessionPane);
                                                        if (m_highlighter) {
                                                            m_highlighter->addView(sessionId,
                                                                                  sessionPane);
                                                        }
                                                        QObject::connect(
                                                            sessionPane,
                                                            &serial::SerialSessionPane::
                                                                paneCloseRequested,
                                                            sessionPane,
                                                            [this](const QString &closedId) {
                                                                m_sessionPanes.remove(closedId);
                                                                if (m_highlighter) {
                                                                    m_highlighter->removeView(
                                                                        closedId);
                                                                }
                                                                if (m_host != nullptr) {
                                                                    m_host->removePane(
                                                                        QStringLiteral(
                                                                            "serial.session.%1")
                                                                            .arg(closedId));
                                                                }
                                                            });
                                                        return sessionPane;
                                                    },
                                                    PaneSpec::Placement::Split});
                                           });
                          return pane;
                      }});
    }

    void deactivate() override
    {
        if (m_pane != nullptr) {
            m_pane->shutdown();
        }
        for (const QString &sessionId : m_sessionPanes.keys()) {
            if (m_host != nullptr) {
                m_host->removePane(QStringLiteral("serial.session.%1").arg(sessionId));
            }
        }
        m_sessionPanes.clear();
        if (m_highlighter) {
            m_highlighter->clearViews();
        }
        m_pane = nullptr;
        m_host = nullptr;
    }

    void startDemo() override
    {
        if (m_pane != nullptr) {
            m_pane->startDemo();
        }
    }

private:
    QString m_workspace;
    std::shared_ptr<Settings> m_settings;
    std::shared_ptr<serial::SerialService> m_service;
    std::shared_ptr<SerialHighlightRouter> m_highlighter;
    std::shared_ptr<StreamPauseController> m_pauseController;
    IToolHost *m_host = nullptr;
    QPointer<serial::SerialPane> m_pane;
    QHash<QString, QPointer<serial::SerialSessionPane>> m_sessionPanes;
};

} // namespace

std::unique_ptr<IToolModule> createSerialModule()
{
    return std::make_unique<SerialModule>();
}

} // namespace egt
