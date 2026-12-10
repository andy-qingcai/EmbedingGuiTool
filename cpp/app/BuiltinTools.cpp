#include "app/BuiltinTools.h"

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
    return registry;
}

} // namespace egt
