# Modbus master/console: QtCore-only domain (PDU/RTU/MBAP), application worker,
# TCP and serial-source transports, one pane. One static library plus its test.
#
# This directory also works as a standalone CMake project for a fast loop.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.21)
    project(egt_modbus VERSION 0.1.0 LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_AUTOMOC ON)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets Network Test)
    add_library(egt_core STATIC ${CMAKE_CURRENT_SOURCE_DIR}/../../core/Settings.cpp)
    target_include_directories(egt_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
    target_link_libraries(egt_core PUBLIC Qt6::Core)
    add_library(egt_platform INTERFACE)
    target_include_directories(egt_platform INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/../..)
    target_link_libraries(egt_platform INTERFACE egt_core Qt6::Widgets Qt6::Network)
endif()

add_library(egt_tool_modbus STATIC
    domain/crc.cpp
    domain/pdu.cpp
    domain/rtu.cpp
    domain/mbap.cpp
    application/dtos.cpp
    application/messages.cpp
    application/runtime.cpp
    application/service.cpp
    infrastructure/tcp_transport.cpp
    infrastructure/rtu_transport.cpp
    presentation/bridge.cpp
    presentation/pane.cpp
    module.cpp
)
target_include_directories(egt_tool_modbus PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_link_libraries(egt_tool_modbus PUBLIC egt_platform Qt6::Network)

add_executable(tst_modbus tests/tst_modbus.cpp)
target_link_libraries(tst_modbus PRIVATE egt_tool_modbus Qt6::Test)
set_target_properties(tst_modbus PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

enable_testing()
add_test(NAME tst_modbus COMMAND tst_modbus)
set_tests_properties(tst_modbus PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
