# RTT terminal tool: domain / application / infrastructure / presentation.
# Self-contained static library plus its own test binary; the workbench
# composition root decides whether to instantiate the module.

set(EGT_RTT_SOURCES
    domain/RttError.cpp
    domain/GdbRsp.cpp
    domain/Layout.cpp
    domain/Ring.cpp
    application/RttMessages.cpp
    application/RttService.cpp
    infrastructure/GdbSession.cpp
    presentation/RttBridge.cpp
    presentation/RttPane.cpp
    module.cpp
)

add_library(egt_tool_rtt STATIC ${EGT_RTT_SOURCES})
target_include_directories(egt_tool_rtt PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(egt_tool_rtt PUBLIC egt_platform Qt6::Network)

enable_testing()

add_executable(tst_rtt
    tests/tst_rtt.cpp
    tests/FakeTarget.cpp
)
target_link_libraries(tst_rtt PRIVATE egt_tool_rtt Qt6::Test)
# The runner expects cpp/build/tst_rtt, not cpp/build/tools/rtt/tst_rtt.
set_target_properties(tst_rtt PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
add_test(NAME tst_rtt COMMAND tst_rtt)
set_tests_properties(tst_rtt PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
