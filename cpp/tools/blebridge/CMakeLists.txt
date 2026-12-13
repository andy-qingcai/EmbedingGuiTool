# Tool target of the BLE-bridge context (one static library per tool, linking
# the platform contracts but never the shell or another tool). The tool is
# self-contained: its transport adapter reaches the serial tool only through
# the published `egt::IRawSource` interface.
add_library(egt_tool_blebridge STATIC
    domain/FrameCodec.h
    domain/FrameCodec.cpp
    domain/Protocol.h
    domain/Protocol.cpp
    domain/RequestTracker.h
    domain/RequestTracker.cpp
    application/BleBridgeApi.h
    application/BleBridgeMessages.h
    application/BleBridgePorts.h
    application/BleBridgeRuntime.h
    application/BleBridgeRuntime.cpp
    application/BleBridgeService.h
    application/BleBridgeService.cpp
    application/BleBridgeTypes.h
    application/BleBridgeTypes.cpp
    infrastructure/SerialSourceTransport.h
    infrastructure/SerialSourceTransport.cpp
    presentation/BleBridgeBridge.h
    presentation/BleBridgeBridge.cpp
    presentation/BleBridgePane.h
    presentation/BleBridgePane.cpp
    module.h
    module.cpp
)
target_include_directories(egt_tool_blebridge PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_link_libraries(egt_tool_blebridge PUBLIC egt_platform Qt6::Widgets)

add_executable(tst_blebridge tests/tst_blebridge.cpp)
target_link_libraries(tst_blebridge PRIVATE egt_tool_blebridge Qt6::Test)
# Keep the test binary next to the other tool tests (cpp/build/tst_blebridge).
set_target_properties(tst_blebridge PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
