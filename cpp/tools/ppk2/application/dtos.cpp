#include "tools/ppk2/application/dtos.h"

namespace egt::ppk2::application {

QString probeStateName(ProbeState state)
{
    switch (state) {
    case ProbeState::Disconnected:
        return QStringLiteral("disconnected");
    case ProbeState::Connecting:
        return QStringLiteral("connecting");
    case ProbeState::Connected:
        return QStringLiteral("connected");
    case ProbeState::Streaming:
        return QStringLiteral("streaming");
    case ProbeState::Error:
        return QStringLiteral("error");
    }
    return QStringLiteral("disconnected");
}

} // namespace egt::ppk2::application
