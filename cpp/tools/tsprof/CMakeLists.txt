# Timestamp trace profiler (TSTRP v2): decoder, span analysis, one worker
# thread, one pane. The four layers and the tool-local composition helper live
# in one static library; tools never link each other.

add_library(egt_tool_tsprof STATIC
    domain/protocol.h
    domain/protocol.cpp
    domain/models.h
    domain/models.cpp
    domain/decoder.h
    domain/decoder.cpp
    domain/stats.h
    domain/stats.cpp
    domain/spans.h
    domain/spans.cpp
    application/ports.h
    application/messages.h
    application/dtos.h
    application/facade.h
    application/service.h
    application/service.cpp
    application/report.h
    application/report.cpp
    infrastructure/file_reader.h
    infrastructure/file_reader.cpp
    presentation/bridge.h
    presentation/bridge.cpp
    presentation/pane.h
    presentation/pane.cpp
    composition.h
    composition.cpp
    module.h
    module.cpp
)
target_include_directories(egt_tool_tsprof PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_link_libraries(egt_tool_tsprof PUBLIC egt_platform)

add_executable(tst_tsprof tests/tst_tsprof.cpp)
target_link_libraries(tst_tsprof PRIVATE egt_tool_tsprof Qt6::Test)
# Keep the test binary beside the other EGT tests (cpp/build/tst_tsprof) even
# though this target is declared in a tool subdirectory.
set_target_properties(tst_tsprof PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

enable_testing()
add_test(NAME tst_tsprof COMMAND tst_tsprof)
set_tests_properties(tst_tsprof PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
