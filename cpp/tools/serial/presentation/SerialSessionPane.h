#pragma once

#include "tools/serial/application/SerialApi.h"

#include <QWidget>

class Settings;

namespace egt {
class IStreamPauseController;
}

namespace egt::serial {

class SerialService;
class SerialSessionView;

/// One serial session in its own dock. The manager pane opens sessions and
/// asks the host to add one of these per session; each is independently
/// draggable/floating and filters the shared service stream by session id.
class SerialSessionPane : public QWidget {
    Q_OBJECT
public:
    SerialSessionPane(SerialService *service, const SessionSnapshot &snapshot,
                      egt::IStreamPauseController *pauseController, Settings *settings,
                      QWidget *parent = nullptr);

    bool highlightAt(qint64 timestampNs);
    void clearHighlight();

signals:
    /// The user asked to remove this dock after its session had already
    /// closed. The pane keeps the received text for analysis until then.
    void paneCloseRequested(const QString &sessionId);

private:
    SerialService *m_service = nullptr;
    egt::IStreamPauseController *m_pauseController = nullptr;
    QString m_sessionId;
    SessionState m_state = SessionState::Closed;
    SerialSessionView *m_view = nullptr;
};

} // namespace egt::serial
