# Firmware analysis: ELF and GNU ld map readers, one worker thread, one pane.
# The four layers and the tool-local composition helper live in one static
# library; tools never link each other.

add_library(egt_tool_firmware STATIC
    domain/errors.h
    domain/report.h
    domain/elf.h
    domain/elf.cpp
    domain/map.h
    domain/map.cpp
    domain/diff.h
    domain/diff.cpp
    application/ports.h
    application/messages.h
    application/dtos.h
    application/facade.h
    application/service.h
    application/service.cpp
    infrastructure/file_reader.h
    infrastructure/file_reader.cpp
    infrastructure/format_sniffer.h
    infrastructure/format_sniffer.cpp
    composition.h
    composition.cpp
    presentation/bridge.h
    presentation/bridge.cpp
    presentation/pane.h
    presentation/pane.cpp
    module.h
    module.cpp
)

target_link_libraries(egt_tool_firmware PUBLIC egt_platform)

add_executable(tst_firmware tests/tst_firmware.cpp)
target_link_libraries(tst_firmware PRIVATE egt_tool_firmware Qt6::Test)
# Keep the test binary beside the other EGT tests (cpp/build/tst_firmware) even
# though this target is declared in a tool subdirectory.
set_target_properties(tst_firmware PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

enable_testing()
add_test(NAME tst_firmware COMMAND tst_firmware)
set_tests_properties(tst_firmware PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
