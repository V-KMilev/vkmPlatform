if(NOT TARGET vkm_test)
    message(FATAL_ERROR
        "vkm_platform's suite requires the target 'vkm_test', which the consuming project must add before "
        "add_subdirectory(vkmPlatform) with VKM_PLATFORM_BUILD_TESTS on; see README.md.")
endif()

file(GLOB _vkm_platform_test_sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
add_executable(vkm_platform_tests ${_vkm_platform_test_sources})
# glfw for its key codes, which the map is checked against, and the null platform a window is made on.
target_link_libraries(vkm_platform_tests PRIVATE
    ${PROJECT_NAME}
    vkm_test
    glfw
)
# Beside vkm_log, where Windows looks for the DLL a program needs.
set_target_properties(vkm_platform_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:vkm_log>)
target_compile_definitions(vkm_platform_tests PRIVATE
    VKM_TEST_SUITE="vkm_platform"
    VKM_TEST_MODULE="$<TARGET_FILE_NAME:vkm_platform_test_module>"
    VKM_TEST_LISTENER="$<TARGET_FILE_NAME:vkm_platform_test_listener>"
    VKM_TEST_EXECUTABLE="$<TARGET_FILE_NAME:vkm_platform_tests>"
)

# The library the suite loads, built as a project builds one, beside the suite: there the suite finds it as it runs, by its name alone.
add_library(vkm_platform_test_module MODULE ${CMAKE_CURRENT_SOURCE_DIR}/fixture/module.cpp)
target_compile_features(vkm_platform_test_module PRIVATE cxx_std_17)
set_target_properties(vkm_platform_test_module PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:vkm_platform_tests>
    RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:vkm_platform_tests>
)
if(WIN32)
    set_target_properties(vkm_platform_test_module PROPERTIES PREFIX "")
endif()
add_dependencies(vkm_platform_tests vkm_platform_test_module)

# A program the suite starts and stops, beside the suite: there it finds the libraries the suite does. A test runs a copy of it from a folder of its own, so its rpath stays absolute whatever the consumer asks: $ORIGIN would name the copy's folder.
add_executable(vkm_platform_test_listener ${CMAKE_CURRENT_SOURCE_DIR}/fixture/listener.cpp)
target_link_libraries(vkm_platform_test_listener PRIVATE ${PROJECT_NAME})
set_target_properties(vkm_platform_test_listener PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:vkm_platform_tests>
    BUILD_RPATH_USE_ORIGIN   OFF
    BUILD_WITH_INSTALL_RPATH OFF
)
add_dependencies(vkm_platform_tests vkm_platform_test_listener)

# Every test the binary lists becomes a ctest when ctest runs: a test added is a test run, with no list to keep.
vkm_discover_tests(vkm_platform_tests vkm_platform)

# The library as a consumer builds it. Each system header is kept to the files that reach it, and no public header opens the doors to GLFW and Windows (public_headers.cmake).
vkm_test_includes("vkm_platform: every include is its own, the standard library's or vkmLog's, and any other only in the files its rule names" ${PROJECT_NAME}
    ALLOW
        "vkm_log/.*"
        "GLFW/glfw3.h in glfw_api.h"
        "windows.h in windows_api.h"
        "timeapi.h in frame_pacer.cpp"
        "shlobj.h in this_process.cpp"
        "dbghelp.h in failure.cpp"
        "linux/close_range.h in child_process.cpp"
        "linux/futex.h in thread_pool.cpp"
        "dlfcn.h|execinfo.h|fcntl.h|link.h|poll.h|sched.h|ucontext.h|unistd.h|sys/[a-z]+[.]h in .*[.]cpp"
)
set(_doors "vkm_platform: no public header but glfw_api.h includes glfw_api.h or windows_api.h")
add_test(NAME "${_doors}"
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${PROJECT_SOURCE_DIR} -P ${CMAKE_CURRENT_SOURCE_DIR}/public_headers.cmake
)
set_tests_properties("${_doors}" PROPERTIES LABELS vkm_platform)
vkm_test_consumer("vkm_platform: a consumer adds it after vkm_log, and without it it stops and says so" ${PROJECT_NAME}
    REQUIRES vkm_log
)

# The suite's own code is held to the library's warnings.
foreach(_target vkm_platform_tests vkm_platform_test_module vkm_platform_test_listener)
    target_compile_options(${_target} PRIVATE ${_vkm_platform_warnings})
endforeach()
