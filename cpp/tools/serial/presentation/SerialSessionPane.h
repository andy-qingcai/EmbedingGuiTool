#pragma once

#include "tools/serial/application/SerialApi.h"

#include <QWidget>

class Settings;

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
                      Settings *settings, QWidget *parent = nullptr);

    bool highlightAt(qint64 timestampNs);
    void clearHighlight();

private:
    SerialService *m_service = nullptr;
    QString m_sessionId;
    SerialSessionView *m_view = nullptr;
};

} // namespace egt::serial
