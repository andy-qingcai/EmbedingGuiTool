# Bus-analysis tool: offline logic-capture CSV/VCD -> UART/I2C/SPI events.
# QtCore-only domain, one worker thread, one pane. The tool links the platform
# contracts but never the shell or another tool.

set(EGT_BUS_HEADERS
    module.h
    domain/Capture.h
    domain/Csv.h
    domain/DecodeConfig.h
    domain/Decoder.h
    domain/Event.h
    domain/I2cDecoder.h
    domain/Import.h
    domain/ImportLimits.h
    domain/SpiDecoder.h
    domain/UartDecoder.h
    domain/Vcd.h
    application/Api.h
    application/BusService.h
    application/Messages.h
    application/Ports.h
    application/Types.h
    infrastructure/CsvFileReader.h
    presentation/BusBridge.h
    presentation/BusPane.h
)

add_library(egt_tool_bus STATIC
    ${EGT_BUS_HEADERS}
    domain/Capture.cpp
    domain/Csv.cpp
    domain/DecodeConfig.cpp
    domain/Decoder.cpp
    domain/Event.cpp
    domain/I2cDecoder.cpp
    domain/Import.cpp
    domain/SpiDecoder.cpp
    domain/UartDecoder.cpp
    domain/Vcd.cpp
    application/BusService.cpp
    infrastructure/CsvFileReader.cpp
    presentation/BusBridge.cpp
    presentation/BusPane.cpp
    module.cpp
)

target_include_directories(egt_tool_bus PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_link_libraries(egt_tool_bus PUBLIC egt_platform Qt6::Widgets)

add_executable(tst_bus tests/tst_bus.cpp)
target_link_libraries(tst_bus PRIVATE egt_tool_bus Qt6::Test)
# Keep the test binary beside the other EGT tests (cpp/build/tst_bus).
set_target_properties(tst_bus PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

enable_testing()
add_test(NAME tst_bus COMMAND tst_bus)
set_tests_properties(tst_bus PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
