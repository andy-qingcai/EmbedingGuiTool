# Tool libraries are self-contained: a directory is only built when it exists.
# New tools add cpp/tools/<id>/CMakeLists.txt and never edit this list.
foreach(_egt_tool firmware hci socket rtt ppk2 autotest)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${_egt_tool}/CMakeLists.txt")
        add_subdirectory("${_egt_tool}")
    endif()
endforeach()
