#include "tools/serial/presentation/SerialSessionPane.h"

#include "core/Settings.h"
#include "platform/StreamPause.h"
#include "tools/serial/application/SerialService.h"
#include "tools/serial/presentation/SerialSessionView.h"

#include <QVBoxLayout>

namespace egt::serial {

SerialSessionPane::SerialSessionPane(SerialService *service, const SessionSnapshot &snapshot,
                                     egt::IStreamPauseController *pauseController,
                                     Settings *settings, QWidget *parent)
    : QWidget(parent), m_service(service), m_pauseController(pauseController),
      m_sessionId(snapshot.id), m_state(snapshot.state)
{
    const FramingMode initialFraming = settings != nullptr
        ? static_cast<FramingMode>(settings->intValue(QStringLiteral("serial/framing"), 0))
        : FramingMode::Chunk;
    if (initialFraming != snapshot.framing) {
        m_service->setFraming(m_sessionId, initialFraming);
    }
    m_view = new SerialSessionView(
        m_sessionId, snapshot.config, initialFraming,
        [this, settings](FramingMode mode) {
            m_service->setFraming(m_sessionId, mode);
            if (settings != nullptr) {
                settings->setValue(QStringLiteral("serial/framing"), static_cast<int>(mode));
            }
        },
        [this](const QByteArray &payload) {
            QString error;
            const qint64 accepted = m_service->send(m_sessionId, payload, &error);
            if (accepted < 0) {
                m_view->appendNotice(error);
            }
        },
        [this]() {
            if (m_state == SessionState::Closed || m_state == SessionState::Error) {
                // The port is already closed; the first click closed it and
                // kept this pane so the text could still be analysed.
                emit paneCloseRequested(m_sessionId);
            } else {
                m_service->closeSession(m_sessionId);
            }
        },
        [this](bool enabled) { m_service->setCapture(m_sessionId, enabled); },
        settings, this);
    m_view->setPauseCallback([this](bool paused) {
        if (m_pauseController != nullptr) {
            m_pauseController->setPaused(m_sessionId, paused);
        }
    });
    m_view->applySnapshot(snapshot);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_view);

    connect(m_service, &SerialService::recordsReady, this,
            [this](const QString &sessionId, const QList<StreamRecord> &records) {
                if (sessionId == m_sessionId) {
                    m_view->appendRecords(records);
                }
            });
    connect(m_service, &SerialService::sessionChanged, this,
            [this](const SessionSnapshot &changed) {
                if (changed.id == m_sessionId) {
                    m_state = changed.state;
                    if ((changed.state == SessionState::Closed
                         || changed.state == SessionState::Error)
                        && m_view->isPaused()) {
                        // A closed session cannot be resumed from this pane;
                        // unfreeze the plot so it does not stay stuck.
                        m_view->setPaused(false);
                    }
                    m_view->applySnapshot(changed);
                }
            });
    connect(m_service, &SerialService::sessionFailed, this,
            [this](const QString &sessionId, const QString &message) {
                if (sessionId == m_sessionId) {
                    m_view->appendNotice(message);
                }
            });
}

bool SerialSessionPane::highlightAt(qint64 timestampNs)
{
    return m_view != nullptr && m_view->highlightAt(timestampNs);
}

void SerialSessionPane::clearHighlight()
{
    if (m_view != nullptr) {
        m_view->clearHighlight();
    }
}

} // namespace egt::serial
