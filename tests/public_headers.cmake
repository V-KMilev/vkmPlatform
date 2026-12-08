# Checks that no public header except glfw_api.h includes glfw_api.h or windows_api.h, so a consumer that does not link glfw never reaches their headers. Run it with cmake -P and -DSOURCE_DIR=<the library's root>.

# A script run with -P has no policies set.
cmake_minimum_required(VERSION 3.28)

file(GLOB_RECURSE _headers RELATIVE "${SOURCE_DIR}" "${SOURCE_DIR}/vkm_platform/*.h")
list(FILTER _headers EXCLUDE REGEX "^vkm_platform/(detail/|glfw_api[.]h$)")
set(_reaching "")
foreach(_header IN LISTS _headers)
    file(STRINGS "${SOURCE_DIR}/${_header}" _doors REGEX "^[ \t]*#[ \t]*include[ \t]*[<\"]vkm_platform/(glfw|windows)_api[.]h[>\"]")
    foreach(_line IN LISTS _doors)
        string(APPEND _reaching "  ${_header}: ${_line}\n")
    endforeach()
endforeach()

if(_reaching)
    message(FATAL_ERROR "A public header includes a door its consumers are not to reach through it:\n${_reaching}")
endif()
