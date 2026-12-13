# CMSIS-SVD register viewer: QtCore-only domain, one worker thread, one pane.
# The tool links the platform contracts but never the shell or another tool.

set(EGT_SVD_HEADERS
    module.h
    domain/Model.h
    domain/Numbers.h
    domain/Parser.h
    domain/Query.h
    application/Dtos.h
    application/Ports.h
    application/SvdApi.h
    application/SvdLoadWorker.h
    application/SvdService.h
    infrastructure/FileLoader.h
    presentation/SvdPane.h
)

add_library(egt_tool_svd STATIC
    ${EGT_SVD_HEADERS}
    domain/Numbers.cpp
    domain/Parser.cpp
    domain/Query.cpp
    application/SvdLoadWorker.cpp
    application/SvdService.cpp
    infrastructure/FileLoader.cpp
    presentation/SvdPane.cpp
    module.cpp
)

target_link_libraries(egt_tool_svd PUBLIC egt_platform Qt6::Widgets)

add_executable(tst_svd tests/tst_svd.cpp)
target_link_libraries(tst_svd PRIVATE egt_tool_svd Qt6::Test)
target_compile_definitions(tst_svd PRIVATE
    EGT_SVD_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
# Keep the test binary beside the other EGT tests (cpp/build/tst_svd).
set_target_properties(tst_svd PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

enable_testing()
add_test(NAME tst_svd COMMAND tst_svd)
set_tests_properties(tst_svd PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
