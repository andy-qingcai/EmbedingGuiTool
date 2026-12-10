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
    tools/serial/SerialWorker.cpp
    tools/serial/SerialSession.cpp
)
target_include_directories(egt_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(egt_core PUBLIC Qt6::Core Qt6::SerialPort)

# Platform contracts (tool host, service registry, module interface).
# Tools link this instead of reaching into the shell or each other.
add_library(egt_platform INTERFACE)
target_include_directories(egt_platform INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(egt_platform INTERFACE egt_core Qt6::Widgets Qt6::Network)

add_library(egt_ui STATIC
    shell/MainWindow.cpp
    tools/serial/SerialPane.cpp
    tools/plot/PlotChart.cpp
    tools/plot/PlotPane.cpp
    tools/heatmap/HeatmapWidget.cpp
    tools/heatmap/HeatmapPane.cpp
)
target_link_libraries(egt_ui PUBLIC egt_core Qt6::Widgets)

add_subdirectory(tools)

add_executable(egt_cpp app/main.cpp)
target_link_libraries(egt_cpp PRIVATE egt_ui)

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

install(TARGETS egt_cpp RUNTIME DESTINATION .)
