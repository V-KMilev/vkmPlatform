if(NOT TARGET vkm_test)
    message(FATAL_ERROR
        "vkm_platform's suite requires the target 'vkm_test', which the consuming project must add before "
        "add_subdirectory(vkmPlatform) with VKM_PLATFORM_BUILD_TESTS on; see README.md.")
endif()

file(GLOB _vkm_platform_test_sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
add_executable(vkm_platform_tests ${_vkm_platform_test_sources})
# glfw, to check the key map against GLFW's codes and to make a window on GLFW's null platform.
target_link_libraries(vkm_platform_tests PRIVATE
    ${PROJECT_NAME}
    vkm_test
    glfw
)
# The window's test on X11 speaks to a server itself, with the headers and the library that GLFW needs to build for X11.
if(GLFW_BUILD_X11)
    find_package(X11 REQUIRED)
    target_sources(vkm_platform_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/x11/window.cpp)
    target_include_directories(vkm_platform_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(vkm_platform_tests PRIVATE X11::X11)
endif()
# Beside vkm_log, because Windows looks for a program's DLLs in its own folder.
set_target_properties(vkm_platform_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:vkm_log>)
target_compile_definitions(vkm_platform_tests PRIVATE
    VKM_TEST_SUITE="vkm_platform"
    VKM_TEST_MODULE="$<TARGET_FILE_NAME:vkm_platform_test_module>"
    VKM_TEST_LISTENER="$<TARGET_FILE_NAME:vkm_platform_test_listener>"
    VKM_TEST_NEEDED="$<TARGET_FILE_NAME:vkm_platform_test_needed>"
    VKM_TEST_NEEDING="$<TARGET_FILE_NAME:vkm_platform_test_needing>"
)

# The library that the suite loads. The suite finds it beside itself, by its name.
add_library(vkm_platform_test_module MODULE ${CMAKE_CURRENT_SOURCE_DIR}/fixture/module.cpp)
target_compile_features(vkm_platform_test_module PRIVATE cxx_std_17)
set_target_properties(vkm_platform_test_module PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:vkm_platform_tests>
    RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:vkm_platform_tests>
)
if(WIN32)
    set_target_properties(vkm_platform_test_module PROPERTIES PREFIX "")
else()
    # It crashes on purpose. UndefinedBehaviorSanitizer would end the program before the crash.
    target_compile_options(vkm_platform_test_module PRIVATE -fno-sanitize=undefined)
endif()
add_dependencies(vkm_platform_tests vkm_platform_test_module)

# A library, and one that it needs. In a folder of their own, because the loader looks beside the program too.
add_library(vkm_platform_test_needed SHARED ${CMAKE_CURRENT_SOURCE_DIR}/fixture/needed.cpp)
add_library(vkm_platform_test_needing MODULE ${CMAKE_CURRENT_SOURCE_DIR}/fixture/needing.cpp)
target_link_libraries(vkm_platform_test_needing PRIVATE vkm_platform_test_needed)
set_target_properties(vkm_platform_test_needed vkm_platform_test_needing PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:vkm_platform_tests>/needing
    RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:vkm_platform_tests>/needing
    BUILD_WITH_INSTALL_RPATH ON
    INSTALL_RPATH            "$ORIGIN"
)
add_dependencies(vkm_platform_tests vkm_platform_test_needing)

# The program that the suite starts and stops, beside the suite, where it finds the same libraries. A test runs a copy of it from another folder, so its rpath is always absolute: $ORIGIN would name the copy's folder.
add_executable(vkm_platform_test_listener ${CMAKE_CURRENT_SOURCE_DIR}/fixture/listener.cpp)
target_link_libraries(vkm_platform_test_listener PRIVATE ${PROJECT_NAME})
set_target_properties(vkm_platform_test_listener PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:vkm_platform_tests>
    BUILD_RPATH_USE_ORIGIN   OFF
    BUILD_WITH_INSTALL_RPATH OFF
)
add_dependencies(vkm_platform_tests vkm_platform_test_listener)

# Every test that the binary lists becomes a CTest when ctest runs.
vkm_discover_tests(vkm_platform_tests vkm_platform)

# These check the library as a consumer builds it. No public header may lead to GLFW's or Windows' headers (public_headers.cmake).
vkm_test_includes("vkm_platform: every file includes only headers that it is allowed to" ${PROJECT_NAME}
    ALLOW
        "vkm_log/.*"
        "GLFW/glfw3(native)?.h in glfw_api.h"
        "windows.h in windows_api.h"
        "winsock2.h|ws2tcpip.h in winsock_api.h"
        "timeapi.h in frame_pacer.cpp"
        "shlobj.h in this_process.cpp"
        "dbghelp.h in failure.cpp"
        "linux/close_range.h in program_start.cpp"
        "termios.h in terminal_process.cpp"
        "linux/futex.h in thread_pool.cpp"
        "pthread.h in thread_local_objects.cpp"
        "dlfcn.h|execinfo.h|fcntl.h|link.h|netinet/[a-z]+[.]h|poll.h|sched.h|ucontext.h|unistd.h|sys/[a-z]+[.]h in .*[.]cpp"
        "tracy/Tracy.hpp in profile.h"
)
set(_doors "vkm_platform: no public header but glfw_api.h leads to GLFW's or Windows' headers")
add_test(NAME "${_doors}"
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${PROJECT_SOURCE_DIR} -P ${CMAKE_CURRENT_SOURCE_DIR}/public_headers.cmake
)
set_tests_properties("${_doors}" PROPERTIES LABELS vkm_platform)
vkm_test_consumer("vkm_platform: a project can add the library, and is told when vkm_log is missing" ${PROJECT_NAME}
    REQUIRES vkm_log
)
vkm_test_calls("vkm_platform: the library calls Tracy only when its profiler is on" ${PROJECT_NAME} "[Tt]racy"
    CALLED ${VKM_PLATFORM_PROFILER}
)
vkm_test_calls("vkm_platform: the library links no call of a pseudo console, or no program with it would start on a Windows older than 10 1809" ${PROJECT_NAME} "PseudoConsole"
    CALLED OFF
)

foreach(_target vkm_platform_tests vkm_platform_test_module vkm_platform_test_needed vkm_platform_test_needing vkm_platform_test_listener)
    target_compile_options(${_target} PRIVATE ${_vkm_platform_warnings})
endforeach()
