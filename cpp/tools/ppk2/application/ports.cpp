#include "tools/ppk2/application/ports.h"

namespace egt::ppk2::application {

QString gatewayErrorKindName(GatewayErrorKind kind)
{
    switch (kind) {
    case GatewayErrorKind::OpenFailed:
        return QStringLiteral("open_failed");
    case GatewayErrorKind::Io:
        return QStringLiteral("io");
    case GatewayErrorKind::Timeout:
        return QStringLiteral("timeout");
    case GatewayErrorKind::DeviceLost:
        return QStringLiteral("device_lost");
    }
    return QStringLiteral("io");
}

} // namespace egt::ppk2::application
