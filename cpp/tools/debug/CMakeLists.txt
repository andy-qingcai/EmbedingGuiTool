# GDB debug tool: an offline-testable GDB Remote Serial Protocol client with
# one worker thread, one QTcpSocket and one pane. Self-contained static
# library plus its own test binary; the workbench composition root decides
# whether to instantiate the module.

set(EGT_DEBUG_SOURCES
    domain/DebugError.cpp
    domain/ElfSymbols.cpp
    domain/RspCodec.cpp
    application/DebugMessages.cpp
    application/DebugService.cpp
    infrastructure/GdbSocket.cpp
    infrastructure/RspClient.cpp
    infrastructure/GdbSession.cpp
    infrastructure/SourceLocator.cpp
    infrastructure/SymbolSource.cpp
    presentation/DebugBridge.cpp
    presentation/DebugPane.cpp
    module.cpp
)

add_library(egt_tool_debug STATIC ${EGT_DEBUG_SOURCES})
target_include_directories(egt_tool_debug PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(egt_tool_debug PUBLIC egt_platform Qt6::Network)

enable_testing()

add_executable(tst_debug tests/tst_debug.cpp)
target_link_libraries(tst_debug PRIVATE egt_tool_debug Qt6::Test)
# The runner expects cpp/build/tst_debug, not cpp/build/tools/debug/tst_debug.
set_target_properties(tst_debug PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
add_test(NAME tst_debug COMMAND tst_debug)
set_tests_properties(tst_debug PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
