cmake_minimum_required(VERSION 3.21)
project(egt_cpp VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets SerialPort Network Test)

add_library(egt_core STATIC
    core/RingBuffer.cpp
    core/SeriesBuffer.cpp
    core/LogBus.cpp
    core/Settings.cpp
)
target_include_directories(egt_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(egt_core PUBLIC Qt6::Core Qt6::SerialPort)

# Workbench source catalogue: provider-neutral source metadata, push/pull
# attach points and the built-in file source. QtCore only, no Widgets and no
# tool headers. Tool-specific providers live with their tool.
add_library(egt_sources STATIC
    core/source/SourceHub.cpp
    core/source/FileSourceProvider.cpp
)
target_include_directories(egt_sources PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(egt_sources PUBLIC Qt6::Core)

# Plot domain: pure QtCore, no widgets. The catalog owns series identity and
# display metadata; the chart consumes it through plain slot numbers.
add_library(egt_plot_domain STATIC
    tools/plot/domain/SeriesCatalog.cpp
)
target_include_directories(egt_plot_domain PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(egt_plot_domain PUBLIC Qt6::Core)

# Platform contracts (tool host, service registry, module interface).
# Tools link this instead of reaching into the shell or each other.
add_library(egt_platform INTERFACE)
target_include_directories(egt_platform INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(egt_platform INTERFACE egt_core Qt6::Widgets Qt6::Network)

# Serial tool: domain/application/infrastructure are QtCore+SerialPort;
# the presentation layer is compiled into egt_ui until the shell is split.
add_library(egt_tool_serial STATIC
    tools/serial/domain/SerialConfig.cpp
    tools/serial/domain/Framing.cpp
    tools/serial/application/SerialApi.cpp
    tools/serial/application/SerialService.cpp
    tools/serial/application/SerialSourceProvider.cpp
    tools/serial/infrastructure/SerialWorker.cpp
)
target_link_libraries(egt_tool_serial PUBLIC egt_platform egt_sources Qt6::SerialPort)

add_library(egt_ui STATIC
    shell/MainWindow.cpp
    app/BuiltinTools.cpp
    tools/serial/presentation/SerialPane.cpp
    tools/serial/presentation/SerialSessionPane.cpp
    tools/serial/presentation/SerialSessionView.cpp
    tools/serial/module.cpp
    tools/plot/PlotChart.cpp
    tools/plot/PlotPane.cpp
    tools/plot/domain/LineParser.cpp
    tools/plot/domain/ParserSpec.cpp
    tools/plot/application/PlotSourceWorker.cpp
    tools/plot/application/PlotFileWorker.cpp
    tools/plot/application/PlotBridge.cpp
    tools/plot/application/ParserRegistry.cpp
    tools/plot/infrastructure/NetworkSource.cpp
    tools/plot/infrastructure/NetworkWorker.cpp
    tools/plot/module.cpp
    tools/heatmap/HeatmapWidget.cpp
    tools/heatmap/HeatmapPane.cpp
    tools/heatmap/domain/FrameSpec.cpp
    tools/heatmap/domain/MatrixFrameDecoder.cpp
    tools/heatmap/application/HeatmapSourceWorker.cpp
    tools/heatmap/application/HeatmapFileWorker.cpp
    tools/crc/domain/Crc.cpp
    tools/crc/presentation/CrcPane.cpp
    tools/crc/module.cpp
    tools/heatmap/module.cpp
)
target_link_libraries(egt_ui PUBLIC egt_core egt_plot_domain egt_tool_serial
    Qt6::Widgets Qt6::Network)

add_subdirectory(tools)

# Headless composition root: CLI runner and read-only MCP stdio server. It
# links the autotest/serial tools, so it must come after add_subdirectory(tools).
add_subdirectory(headless)

# GUI subsystem on Windows: double-clicking egt_cpp.exe must not open a console
# window. Qt's entry-point library supplies WinMain; logs go to the log dock.
# The benchmark stays a console program so its output remains visible.
add_executable(egt_cpp WIN32 app/main.cpp)
target_link_libraries(egt_cpp PRIVATE egt_ui egt_tools)
set_target_properties(egt_cpp PROPERTIES WIN32_EXECUTABLE TRUE)

add_executable(egt_bench app/benchmark.cpp)
target_link_libraries(egt_bench PRIVATE egt_ui Qt6::Widgets)

enable_testing()
add_executable(tst_core tests/tst_core.cpp)
target_link_libraries(tst_core PRIVATE egt_core Qt6::Test)
add_test(NAME tst_core COMMAND tst_core)

add_executable(tst_plot tests/tst_plot.cpp)
target_link_libraries(tst_plot PRIVATE egt_ui Qt6::Test)
add_test(NAME tst_plot COMMAND tst_plot)
set_tests_properties(tst_plot PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Gui-less on purpose: the catalog must build and test with QtCore only.
add_executable(tst_series_catalog tests/tst_series_catalog.cpp)
target_link_libraries(tst_series_catalog PRIVATE egt_plot_domain Qt6::Test)
target_compile_definitions(tst_series_catalog PRIVATE
    EGT_CPP_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME tst_series_catalog COMMAND tst_series_catalog)

add_executable(tst_plot_parser_registry tests/tst_plot_parser_registry.cpp)
target_link_libraries(tst_plot_parser_registry PRIVATE egt_ui Qt6::Test)
add_test(NAME tst_plot_parser_registry COMMAND tst_plot_parser_registry)
set_tests_properties(tst_plot_parser_registry PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Bounded worker -> GUI hand-off. PlotBridge.cpp is part of egt_ui.
add_executable(tst_plot_bridge tests/tst_plot_bridge.cpp)
target_link_libraries(tst_plot_bridge PRIVATE egt_ui Qt6::Test)
add_test(NAME tst_plot_bridge COMMAND tst_plot_bridge)
set_tests_properties(tst_plot_bridge PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(tst_app tests/tst_app.cpp)
target_link_libraries(tst_app PRIVATE egt_ui egt_tools Qt6::Test)
add_test(NAME tst_app COMMAND tst_app)
set_tests_properties(tst_app PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(tst_shell tests/tst_shell.cpp)
target_link_libraries(tst_shell PRIVATE egt_ui Qt6::Test)
add_test(NAME tst_shell COMMAND tst_shell)
set_tests_properties(tst_shell PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(tst_crc tests/tst_crc.cpp)
target_link_libraries(tst_crc PRIVATE egt_ui Qt6::Test)
add_test(NAME tst_crc COMMAND tst_crc)

add_executable(tst_heatmap tests/tst_heatmap.cpp)
target_link_libraries(tst_heatmap PRIVATE egt_ui Qt6::Test)
add_test(NAME tst_heatmap COMMAND tst_heatmap)

add_executable(tst_serial tests/tst_serial.cpp)
target_link_libraries(tst_serial PRIVATE egt_tool_serial Qt6::Test)
add_test(NAME tst_serial COMMAND tst_serial)

# egt_sources comes in through egt_tool_serial's PUBLIC link; naming it here
# too only produces a duplicate-library warning.
add_executable(tst_sources tests/tst_sources.cpp)
target_link_libraries(tst_sources PRIVATE egt_tool_serial Qt6::Test)
add_test(NAME tst_sources COMMAND tst_sources)
set_tests_properties(tst_sources PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

foreach(_egt_tool_test hci firmware socket rtt ppk2 autotest debug blebridge imu svd qlog tsprof probe bus fwmerge modbus)
    if(TARGET tst_${_egt_tool_test} AND NOT TEST tst_${_egt_tool_test})
        add_test(NAME tst_${_egt_tool_test} COMMAND tst_${_egt_tool_test})
        set_tests_properties(tst_${_egt_tool_test} PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endif()
endforeach()
set_tests_properties(tst_serial PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

install(TARGETS egt_cpp RUNTIME DESTINATION .)
