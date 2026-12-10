set(EGT_AUTOTEST_HEADERS
    module.h
    domain/Errors.h
    domain/Hex.h
    domain/Matching.h
    domain/Plan.h
    domain/Report.h
    domain/TextCodec.h
    domain/Variables.h
    application/Dtos.h
    application/Facade.h
    application/Messages.h
    application/Ports.h
    application/Runtime.h
    application/Service.h
    infrastructure/ReportWriter.h
    infrastructure/SerialSourceAdapter.h
    presentation/Bridge.h
    presentation/FlowEditor.h
    presentation/OpenSerialDialog.h
    presentation/Pane.h
)

add_library(egt_tool_autotest STATIC
    ${EGT_AUTOTEST_HEADERS}
    domain/Hex.cpp
    domain/Matching.cpp
    domain/Plan.cpp
    domain/Report.cpp
    domain/TextCodec.cpp
    domain/Variables.cpp
    application/Dtos.cpp
    application/Messages.cpp
    application/Runtime.cpp
    application/Service.cpp
    infrastructure/ReportWriter.cpp
    infrastructure/SerialSourceAdapter.cpp
    presentation/Bridge.cpp
    presentation/FlowEditor.cpp
    presentation/OpenSerialDialog.cpp
    presentation/Pane.cpp
    module.cpp
)
target_link_libraries(egt_tool_autotest PUBLIC egt_platform egt_tool_serial Qt6::Core Qt6::Widgets)
if(APPLE)
    # The domain text codec uses iconv for encodings Qt does not ship (gbk, ...).
    target_link_libraries(egt_tool_autotest PRIVATE "-liconv")
endif()

add_executable(tst_autotest tests/tst_autotest.cpp)
target_link_libraries(tst_autotest PRIVATE egt_tool_autotest Qt6::Test)
set_target_properties(tst_autotest PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
add_test(NAME tst_autotest COMMAND tst_autotest)
set_tests_properties(tst_autotest PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
