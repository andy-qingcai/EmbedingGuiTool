#include "app/BuiltinTools.h"

#include "tools/crc/module.h"
#include "tools/heatmap/module.h"
#include "tools/hci/module.h"
#include "tools/plot/module.h"
#include "tools/rtt/module.h"
#include "tools/serial/module.h"

// Tools in parallel worktrees appear by adding cpp/tools/<id>/module.h; the
// composition root picks them up without touching this file. A tool only
// becomes visible when its directory and CMake target are present.
#if defined(__has_include)
#    if __has_include("tools/ppk2/module.h")
#        include "tools/ppk2/module.h"
#        define EGT_HAS_PPK2 1
#    endif
#    if __has_include("tools/socket/module.h")
#        include "tools/socket/module.h"
#        define EGT_HAS_SOCKET 1
#    endif
#    if __has_include("tools/firmware/module.h")
#        include "tools/firmware/module.h"
#        define EGT_HAS_FIRMWARE 1
#    endif
#    if __has_include("tools/autotest/module.h")
#        include "tools/autotest/module.h"
#        define EGT_HAS_AUTOTEST 1
#    endif
#endif

namespace egt {

ToolRegistry makeBuiltinTools()
{
    ToolRegistry registry;
    registry.add(createSerialModule());
#ifdef EGT_HAS_PPK2
    registry.add(createPpk2Module());
#endif
    registry.add(createPlotModule());
    registry.add(createHeatmapModule());
    registry.add(createCrcModule());
#ifdef EGT_HAS_SOCKET
    registry.add(createSocketModule());
#endif
#ifdef EGT_HAS_FIRMWARE
    registry.add(createFirmwareModule());
#endif
    registry.add(createRttModule());
    registry.add(createHciModule());
#ifdef EGT_HAS_AUTOTEST
    registry.add(createAutotestModule());
#endif
    return registry;
}

} // namespace egt
