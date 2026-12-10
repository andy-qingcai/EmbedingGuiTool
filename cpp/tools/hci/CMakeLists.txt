# Tool target of the HCI-log context (project pattern: one static library per
# tool, linking the platform contracts but never the shell or another tool).
add_library(egt_tool_hci STATIC
    domain/Btsnoop.h
    domain/Btsnoop.cpp
    domain/Hci.h
    domain/Hci.cpp
    application/HciTypes.h
    application/HciApi.h
    application/HciPorts.h
    application/HciMessages.h
    application/HciFilter.cpp
    application/HciRuntime.h
    application/HciRuntime.cpp
    application/HciService.h
    application/HciService.cpp
    infrastructure/FileSource.h
    infrastructure/FileSource.cpp
    presentation/HciBridge.h
    presentation/HciBridge.cpp
    presentation/HciPane.h
    presentation/HciPane.cpp
    module.h
    module.cpp
)
target_include_directories(egt_tool_hci PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../..)
target_link_libraries(egt_tool_hci PUBLIC egt_platform Qt6::Widgets)

add_executable(tst_hci tests/tst_hci.cpp)
target_link_libraries(tst_hci PRIVATE egt_tool_hci Qt6::Test)
# Keep the test binary next to the other tool tests (cpp/build/tst_hci).
set_target_properties(tst_hci PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
