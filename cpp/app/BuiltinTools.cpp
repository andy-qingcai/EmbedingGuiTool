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
#    if __has_include("tools/debug/module.h")
#        include "tools/debug/module.h"
#        define EGT_HAS_DEBUG 1
#    endif
#    if __has_include("tools/blebridge/module.h")
#        include "tools/blebridge/module.h"
#        define EGT_HAS_BLEBRIDGE 1
#    endif
#    if __has_include("tools/imu/module.h")
#        include "tools/imu/module.h"
#        define EGT_HAS_IMU 1
#    endif
#    if __has_include("tools/svd/module.h")
#        include "tools/svd/module.h"
#        define EGT_HAS_SVD 1
#    endif
#    if __has_include("tools/qlog/module.h")
#        include "tools/qlog/module.h"
#        define EGT_HAS_QLOG 1
#    endif
#    if __has_include("tools/tsprof/module.h")
#        include "tools/tsprof/module.h"
#        define EGT_HAS_TSPROF 1
#    endif
#    if __has_include("tools/probe/module.h")
#        include "tools/probe/module.h"
#        define EGT_HAS_PROBE 1
#    endif
#    if __has_include("tools/bus/module.h")
#        include "tools/bus/module.h"
#        define EGT_HAS_BUS 1
#    endif
#    if __has_include("tools/fwmerge/module.h")
#        include "tools/fwmerge/module.h"
#        define EGT_HAS_FWMERGE 1
#    endif
#    if __has_include("tools/modbus/module.h")
#        include "tools/modbus/module.h"
#        define EGT_HAS_MODBUS 1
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
#ifdef EGT_HAS_DEBUG
    registry.add(createDebugModule());
#endif
#ifdef EGT_HAS_BLEBRIDGE
    registry.add(createBleBridgeModule());
#endif
#ifdef EGT_HAS_IMU
    registry.add(createImuModule());
#endif
#ifdef EGT_HAS_SVD
    registry.add(createSvdModule());
#endif
#ifdef EGT_HAS_QLOG
    registry.add(createQlogModule());
#endif
#ifdef EGT_HAS_TSPROF
    registry.add(createTsprofModule());
#endif
#ifdef EGT_HAS_PROBE
    registry.add(createProbeModule());
#endif
#ifdef EGT_HAS_BUS
    registry.add(createBusModule());
#endif
#ifdef EGT_HAS_FWMERGE
    registry.add(createFwmergeModule());
#endif
#ifdef EGT_HAS_MODBUS
    registry.add(createModbusModule());
#endif
    return registry;
}

} // namespace egt
