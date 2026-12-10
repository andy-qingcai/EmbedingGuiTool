# Network debugging tool: four layers, one static library plus its QtTest.
add_library(egt_tool_socket STATIC
    domain/endpoint.cpp
    domain/mode.cpp
    domain/state.cpp
    domain/message.cpp
    domain/formatting.cpp
    domain/message_buffer.cpp
    application/messages.cpp
    application/runtime.cpp
    application/service.cpp
    infrastructure/qt_transport.cpp
    presentation/bridge.cpp
    presentation/socket_pane.cpp
    presentation/socket_module.cpp
    module.cpp
)
target_include_directories(egt_tool_socket PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(egt_tool_socket PUBLIC egt_platform Qt6::Network)

enable_testing()
add_executable(tst_socket tests/tst_socket.cpp)
target_link_libraries(tst_socket PRIVATE egt_tool_socket Qt6::Test)
add_test(NAME tst_socket COMMAND tst_socket)
set_tests_properties(tst_socket PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The requested smoke command looks for cpp/build/tst_socket.
set_target_properties(tst_socket PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
