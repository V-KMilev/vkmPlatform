if(NOT TARGET vkm_test)
    message(FATAL_ERROR
        "vkm_platform's suite requires the target 'vkm_test', which the consuming project must add before "
        "add_subdirectory(vkmPlatform) with VKM_PLATFORM_BUILD_TESTS on; see README.md.")
endif()

file(GLOB _vkm_platform_test_sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
add_executable(vkm_platform_tests ${_vkm_platform_test_sources})
target_link_libraries(vkm_platform_tests PRIVATE
    ${PROJECT_NAME}
    vkm_test
)
# Beside vkm_log, where Windows looks for the DLL a program needs.
set_target_properties(vkm_platform_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY $<TARGET_FILE_DIR:vkm_log>)
target_compile_definitions(vkm_platform_tests PRIVATE
    VKM_TEST_SUITE="vkm_platform"
    VKM_TEST_EXECUTABLE="$<TARGET_FILE_NAME:vkm_platform_tests>"
)

# Every test the binary lists becomes a ctest when ctest runs: a test added is a test run, with no list to keep.
vkm_discover_tests(vkm_platform_tests vkm_platform)

# The library as a consumer builds it. Each system header is kept to the files that reach it.
vkm_test_includes("vkm_platform: every include is its own, the standard library's or vkmLog's, and any other only in the files its rule names" ${PROJECT_NAME}
    ALLOW
        "vkm_log/.*"
        "windows.h in windows_api.h"
        "timeapi.h in frame_pacer.cpp"
        "shlobj.h in this_process.cpp"
        "linux/futex.h in thread_pool.cpp"
        "fcntl.h|sched.h|unistd.h|sys/[a-z]+[.]h in .*[.]cpp"
)
vkm_test_consumer("vkm_platform: a consumer adds it after vkm_log, and without it it stops and says so" ${PROJECT_NAME}
    REQUIRES vkm_log
)

# The suite's own code is held to the library's warnings.
target_compile_options(vkm_platform_tests PRIVATE ${_vkm_platform_warnings})
