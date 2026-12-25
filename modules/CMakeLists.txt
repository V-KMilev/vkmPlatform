# GLFW gives the window, its input and the monitors. Its docs, tests, examples and install rules are off, because the consumer installs what it ships.
message("[VKM_PLATFORM] Modules:")
message("\t- glfw | Path: ${CMAKE_CURRENT_SOURCE_DIR}/glfw (https://github.com/glfw/glfw)")

set(GLFW_BUILD_DOCS     OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL        OFF CACHE BOOL "" FORCE)
# GLFW is static unless the consumer says otherwise. If this were left empty, GLFW would follow a BUILD_SHARED_LIBS that the consumer set for its own libraries.
if(NOT GLFW_LIBRARY_TYPE)
    set(GLFW_LIBRARY_TYPE STATIC CACHE STRING "GLFW's library type: STATIC unless the consumer says" FORCE)
endif()

# SYSTEM makes GLFW's headers system headers here, so the library's warnings do not apply to them.
add_subdirectory(glfw SYSTEM)
