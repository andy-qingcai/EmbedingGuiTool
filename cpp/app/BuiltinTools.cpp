#include "app/BuiltinTools.h"

#include "tools/crc/module.h"
#include "tools/hci/module.h"
#include "tools/rtt/module.h"
#include "tools/heatmap/module.h"
#include "tools/plot/module.h"
#include "tools/serial/module.h"

namespace egt {

ToolRegistry makeBuiltinTools()
{
    ToolRegistry registry;
    registry.add(createSerialModule());
    registry.add(createPlotModule());
    registry.add(createHeatmapModule());
    registry.add(createCrcModule());
    registry.add(createHciModule());
    registry.add(createRttModule());
    return registry;
}

} // namespace egt
