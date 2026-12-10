# PPK2 tool: domain / application / infrastructure / presentation.
# The shell registers createPpk2Module() from module.h explicitly.

find_package(Threads REQUIRED)

# Domain + application are pure C++/QtCore: the CMake split keeps Qt Widgets out
# of the layers that must not know about widgets.
add_library(egt_ppk2_core STATIC
    domain/model.cpp
    domain/model.h
    domain/protocol.cpp
    domain/protocol.h
    domain/converter.cpp
    domain/converter.h
    application/clock.cpp
    application/clock.h
    application/dtos.cpp
    application/dtos.h
    application/ports.cpp
    application/ports.h
    application/facade.h
    application/pipeline.cpp
    application/pipeline.h
    application/stats.cpp
    application/stats.h
    application/messages.cpp
    application/messages.h
    application/runtime.cpp
    application/runtime.h
    application/service.cpp
    application/service.h
)
target_include_directories(egt_ppk2_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_link_libraries(egt_ppk2_core PUBLIC Qt6::Core Threads::Threads)

add_library(egt_tool_ppk2 STATIC
    infrastructure/gateway.cpp
    infrastructure/gateway.h
    infrastructure/qserial_port.cpp
    infrastructure/qserial_port.h
    infrastructure/mock_device.cpp
    infrastructure/mock_device.h
    infrastructure/fake_gateway.cpp
    infrastructure/fake_gateway.h
    infrastructure/fake_capture.cpp
    infrastructure/fake_capture.h
    infrastructure/npz_capture.cpp
    infrastructure/npz_capture.h
    presentation/envelope.cpp
    presentation/envelope.h
    presentation/chart.cpp
    presentation/chart.h
    presentation/bridge.cpp
    presentation/bridge.h
    presentation/view.cpp
    presentation/view.h
    module.cpp
    module.h
)
target_include_directories(egt_tool_ppk2 PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_link_libraries(egt_tool_ppk2 PUBLIC egt_ppk2_core)
target_link_libraries(egt_tool_ppk2 PUBLIC egt_platform Qt6::SerialPort)

add_executable(tst_ppk2
    tests/main.cpp
    tests/support.h
    tests/test_domain.cpp
    tests/test_application.cpp
    tests/test_infrastructure.cpp
    tests/test_gui.cpp
)
target_link_libraries(tst_ppk2 PRIVATE egt_tool_ppk2 Qt6::Test)
# The documented command runs cpp/build/tst_ppk2, like the existing tool tests.
set_target_properties(tst_ppk2 PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
add_test(NAME tst_ppk2 COMMAND tst_ppk2)
set_tests_properties(tst_ppk2 PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
