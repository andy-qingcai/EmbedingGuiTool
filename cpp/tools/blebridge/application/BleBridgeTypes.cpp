#include "tools/blebridge/application/BleBridgeTypes.h"

namespace egt::blebridge {

QString linkStateKey(BridgeLinkState state)
{
    switch (state) {
    case BridgeLinkState::Detached:
        return QStringLiteral("detached");
    case BridgeLinkState::Attached:
        return QStringLiteral("attached");
    case BridgeLinkState::Failed:
        return QStringLiteral("failed");
    }
    return QStringLiteral("detached");
}

} // namespace egt::blebridge
