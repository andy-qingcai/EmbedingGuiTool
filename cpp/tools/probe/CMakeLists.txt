# Debug-probe manager: external pyOCD/OpenOCD GDB Server plus CLI flashing.
# QtCore-only domain (config/validation/argument vectors), a QProcess runtime,
# one service and one pane. EGT never opens USB; the external process owns the
# probe and is only launched by an explicit user action.

set(EGT_PROBE_SOURCES
    domain/ProbeTypes.h
    domain/ProbeTypes.cpp
    domain/ProbeCommand.h
    domain/ProbeCommand.cpp
    application/Dtos.h
    application/Messages.h
    application/Messages.cpp
    application/Ports.h
    application/ProbeApi.h
    application/ProbeService.h
    application/ProbeService.cpp
    infrastructure/BoundedOutput.h
    infrastructure/BoundedOutput.cpp
    infrastructure/ProbeLogFile.h
    infrastructure/ProbeLogFile.cpp
    infrastructure/QProcessProbeRuntime.h
    infrastructure/QProcessProbeRuntime.cpp
    presentation/ProbeBridge.h
    presentation/ProbeBridge.cpp
    presentation/ProbePane.h
    presentation/ProbePane.cpp
    module.h
    module.cpp
)

add_library(egt_tool_probe STATIC ${EGT_PROBE_SOURCES})
target_include_directories(egt_tool_probe PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_link_libraries(egt_tool_probe PUBLIC egt_platform Qt6::Widgets)

add_executable(tst_probe tests/tst_probe.cpp)
target_link_libraries(tst_probe PRIVATE egt_tool_probe Qt6::Test)
# Keep the test binary beside the other EGT tests (cpp/build/tst_probe).
set_target_properties(tst_probe PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

enable_testing()
add_test(NAME tst_probe COMMAND tst_probe)
set_tests_properties(tst_probe PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
