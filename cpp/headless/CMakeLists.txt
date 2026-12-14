# Headless autotest runner + MCP stdio server. This is a composition root, not
# a tool: it links the serial tool's published IRawSource and the autotest
# domain/application/infrastructure, and never includes a presentation header.
add_library(egt_headless_core STATIC
    src/Cli.cpp
    src/McpServer.cpp
    src/ReportFormats.cpp
    src/Runner.cpp
)
target_include_directories(egt_headless_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(egt_headless_core PUBLIC
    egt_tool_autotest
    egt_tool_serial
    egt_platform
    Qt6::Core
)
target_compile_definitions(egt_headless_core PUBLIC EGT_HEADLESS_VERSION="0.1.0")

add_executable(egt_headless src/main.cpp)
target_link_libraries(egt_headless PRIVATE egt_headless_core)
set_target_properties(egt_headless PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

add_executable(tst_headless tests/tst_headless.cpp)
target_link_libraries(tst_headless PRIVATE egt_headless_core Qt6::Test)
target_compile_definitions(tst_headless PRIVATE
    EGT_HEADLESS_BINARY="$<SHELL_PATH:$<TARGET_FILE:egt_headless>>"
    EGT_HEADLESS_FIXTURES="$<SHELL_PATH:${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures>"
)
add_dependencies(tst_headless egt_headless)
set_target_properties(tst_headless PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
# The root calls enable_testing() after this subdirectory; without this the
# add_test below would be silently dropped from CTest.
enable_testing()
add_test(NAME tst_headless COMMAND tst_headless)
set_tests_properties(tst_headless PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
