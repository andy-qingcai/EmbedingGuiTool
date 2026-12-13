# QuickLog decoder: pure QtCore domain (wire format / dictionary / parser),
# an ELF + JSON dictionary adapter, one worker thread and one pane.
#
# This directory is also a standalone CMake project so the tool can be built
# and tested in its own worktree without touching cpp/CMakeLists.txt,
# cpp/tools/CMakeLists.txt or cpp/app/BuiltinTools.cpp. When included by the
# workbench (add_subdirectory(tools) -> add_subdirectory(qlog)) those targets
# already exist and the guard below is skipped.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.21)
    project(egt_qlog VERSION 0.1.0 LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_AUTOMOC ON)
    set(CMAKE_AUTOUIC ON)
    set(CMAKE_AUTORCC ON)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets Test)
    add_library(egt_core STATIC ${CMAKE_CURRENT_SOURCE_DIR}/../../core/Settings.cpp)
    target_include_directories(egt_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
    target_link_libraries(egt_core PUBLIC Qt6::Core)
    add_library(egt_platform INTERFACE)
    target_include_directories(egt_platform INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/../..)
    target_link_libraries(egt_platform INTERFACE egt_core Qt6::Widgets)
endif()

add_library(egt_tool_qlog STATIC
    domain/QlogProtocol.h
    domain/QlogProtocol.cpp
    domain/QlogScanner.h
    domain/QlogScanner.cpp
    domain/QlogDictionary.h
    domain/QlogDictionary.cpp
    domain/QlogFieldDecoder.h
    domain/QlogFieldDecoder.cpp
    domain/QlogFormatter.h
    domain/QlogFormatter.cpp
    domain/QlogStreamParser.h
    domain/QlogStreamParser.cpp
    application/QlogTypes.h
    application/QlogMessages.h
    application/QlogPorts.h
    application/QlogApi.h
    application/QlogFilter.cpp
    application/QlogRuntime.h
    application/QlogRuntime.cpp
    application/QlogService.h
    application/QlogService.cpp
    infrastructure/ElfDictionary.h
    infrastructure/ElfDictionary.cpp
    infrastructure/DictionaryLoader.h
    infrastructure/DictionaryLoader.cpp
    infrastructure/FileSource.h
    infrastructure/FileSource.cpp
    presentation/QlogBridge.h
    presentation/QlogBridge.cpp
    presentation/QlogPane.h
    presentation/QlogPane.cpp
    module.h
    module.cpp
)
target_include_directories(egt_tool_qlog PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_link_libraries(egt_tool_qlog PUBLIC egt_platform Qt6::Widgets)

add_executable(tst_qlog tests/tst_qlog.cpp)
target_link_libraries(tst_qlog PRIVATE egt_tool_qlog Qt6::Test)
# Keep the test binary beside the other EGT tests (cpp/build/tst_qlog) when the
# workbench includes this directory.
set_target_properties(tst_qlog PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

enable_testing()
add_test(NAME tst_qlog COMMAND tst_qlog)
set_tests_properties(tst_qlog PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
