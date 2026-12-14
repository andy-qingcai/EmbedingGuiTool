# Tool libraries are self-contained: a directory is only built when it exists.
# New tools add cpp/tools/<id>/CMakeLists.txt and never edit this list.
set(_egt_tool_targets)
foreach(_egt_tool firmware hci socket rtt ppk2 autotest debug blebridge imu svd qlog tsprof probe bus fwmerge modbus)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${_egt_tool}/CMakeLists.txt")
        add_subdirectory("${_egt_tool}")
        if(TARGET egt_tool_${_egt_tool})
            list(APPEND _egt_tool_targets egt_tool_${_egt_tool})
        endif()
    endif()
endforeach()

# One interface target for the composition root; adding a tool directory
# needs no edit here beyond the discovery list.
if(_egt_tool_targets)
    add_library(egt_tools INTERFACE)
    target_link_libraries(egt_tools INTERFACE ${_egt_tool_targets})
else()
    add_library(egt_tools INTERFACE)
endif()
