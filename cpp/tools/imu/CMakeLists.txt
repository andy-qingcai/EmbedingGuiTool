# IMU tool: AMSP frame codec, bounded history, worker and pane.
# Domain/application stay QtCore-only; only presentation and the module know
# about widgets. The shell registers createImuModule() explicitly.

set(EGT_IMU_HEADERS
    module.h
    domain/AmspProtocol.h
    domain/Commands.h
    domain/Messages.h
    domain/SampleHistory.h
    domain/AttitudeFilter.h
    application/Dtos.h
    application/Ports.h
    application/Facade.h
    application/Worker.h
    application/Service.h
    infrastructure/SerialSourceTransport.h
    infrastructure/Simulator.h
    presentation/Bridge.h
    presentation/Chart.h
    presentation/OpenSerialDialog.h
    presentation/Pane.h
)

add_library(egt_tool_imu STATIC
    ${EGT_IMU_HEADERS}
    domain/AmspProtocol.cpp
    domain/Commands.cpp
    domain/Messages.cpp
    domain/SampleHistory.cpp
    domain/AttitudeFilter.cpp
    application/Worker.cpp
    application/Service.cpp
    infrastructure/SerialSourceTransport.cpp
    infrastructure/Simulator.cpp
    presentation/Bridge.cpp
    presentation/Chart.cpp
    presentation/OpenSerialDialog.cpp
    presentation/Pane.cpp
    module.cpp
)
target_include_directories(egt_tool_imu PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_link_libraries(egt_tool_imu PUBLIC egt_platform Qt6::Core Qt6::Widgets)

add_executable(tst_imu tests/tst_imu.cpp)
target_link_libraries(tst_imu PRIVATE egt_tool_imu Qt6::Test)
set_target_properties(tst_imu PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
add_test(NAME tst_imu COMMAND tst_imu)
set_tests_properties(tst_imu PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
