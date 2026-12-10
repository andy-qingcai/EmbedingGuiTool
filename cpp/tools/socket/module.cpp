#include "tools/socket/module.h"

#include "platform/ToolModule.h"
#include "tools/socket/application/service.h"
#include "tools/socket/infrastructure/qt_transport.h"
#include "tools/socket/presentation/socket_module.h"

namespace egt {

std::unique_ptr<IToolModule> createSocketModule()
{
    // The tool's composition root: one Qt-backed service per connection. The
    // presentation layer itself only knows the NetApi facade.
    return std::make_unique<socket::SocketToolModule>([]() -> std::unique_ptr<socket::NetApi> {
        return std::make_unique<socket::SocketService>(socket::qtTransportFactory());
    });
}

} // namespace egt
