# Firmware merge: Intel HEX / BIN parsing, sparse image merge, compare and
# export. Domain is QtCore-only; application is synchronous; one pane.
#
# This directory also works as a standalone CMake project so the tool can be
# built and tested without the workbench. The guard mirrors the other tools.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.21)
    project(egt_fwmerge VERSION 0.1.0 LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_AUTOMOC ON)
    set(CMAKE_AUTORCC ON)
    set(CMAKE_AUTOUIC ON)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets Test)
    add_library(egt_core STATIC ${CMAKE_CURRENT_SOURCE_DIR}/../../core/Settings.cpp)
    target_include_directories(egt_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
    target_link_libraries(egt_core PUBLIC Qt6::Core)
    add_library(egt_platform INTERFACE)
    target_include_directories(egt_platform INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/../..)
    target_link_libraries(egt_platform INTERFACE egt_core Qt6::Widgets)
endif()

add_library(egt_tool_fwmerge STATIC
    domain/errors.h
    domain/image.h
    domain/image.cpp
    domain/intel_hex.h
    domain/intel_hex.cpp
    domain/binary.h
    domain/binary.cpp
    application/dtos.h
    application/messages.h
    application/format.h
    application/format.cpp
    application/ports.h
    application/facade.h
    application/service.h
    application/service.cpp
    infrastructure/file_store.h
    infrastructure/file_store.cpp
    composition.h
    composition.cpp
    presentation/pane.h
    presentation/pane.cpp
    module.h
    module.cpp
)
target_include_directories(egt_tool_fwmerge PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_link_libraries(egt_tool_fwmerge PUBLIC egt_platform Qt6::Widgets)

add_executable(tst_fwmerge tests/tst_fwmerge.cpp)
target_link_libraries(tst_fwmerge PRIVATE egt_tool_fwmerge Qt6::Test)
# Keep the test binary beside the other EGT tests (cpp/build/tst_fwmerge).
set_target_properties(tst_fwmerge PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

enable_testing()
add_test(NAME tst_fwmerge COMMAND tst_fwmerge)
set_tests_properties(tst_fwmerge PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
