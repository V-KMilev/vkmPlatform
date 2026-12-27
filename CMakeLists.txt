cmake_minimum_required(VERSION 3.28.0)

project(vkm_platform VERSION 1.0.0 LANGUAGES CXX)

# An MSVC-style driver is refused too: clang-cl is Clang, but it reads -Wall as every warning there is.
if(NOT CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$" OR NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "GNU")
    message(FATAL_ERROR
        "vkm_platform builds with GCC or Clang through a GNU-style driver, not ${CMAKE_CXX_COMPILER} "
        "(${CMAKE_CXX_COMPILER_ID}): set CMAKE_CXX_COMPILER to g++ or clang++; see README.md."
    )
endif()

message("[VKM_PLATFORM] Building vkm_platform v${PROJECT_VERSION}")

# The consumer adds vkm_log, so its lines and the library's go to one log.
if(NOT TARGET vkm_log)
    message(FATAL_ERROR
        "vkm_platform requires the target 'vkm_log', which the consuming project must add before "
        "add_subdirectory(vkmPlatform); see README.md.")
endif()

option(VKM_PLATFORM_PROFILER "The pool's pieces, tasks and joins as Tracy zones; needs the consumer's TracyClient target" OFF)

if(VKM_PLATFORM_PROFILER AND NOT TARGET TracyClient)
    message(FATAL_ERROR
        "VKM_PLATFORM_PROFILER needs the target 'TracyClient', which the consuming project must add "
        "before add_subdirectory(vkmPlatform); see README.md.")
endif()

# GLFW: a consumer brings none of its own.
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/modules)

file(GLOB_RECURSE _vkm_platform_sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/vkm_platform/*.cpp)

add_library(${PROJECT_NAME} STATIC ${_vkm_platform_sources})
set_target_properties(${PROJECT_NAME} PROPERTIES POSITION_INDEPENDENT_CODE ON)

# The include folder is the repository's root, so an include names the library: "vkm_platform/window/window.h". No consumer includes vkm_platform/detail/.
target_include_directories(${PROJECT_NAME} PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
    $<INSTALL_INTERFACE:include>
)

target_link_libraries(${PROJECT_NAME} PUBLIC
    vkm_log
)

target_compile_features(${PROJECT_NAME} PUBLIC cxx_std_17)

# GLFW is linked privately, so a consumer compiles against it only when it links glfw itself (glfw_api.h). The link still reaches whatever links this static library.
find_package(Threads REQUIRED)
target_link_libraries(${PROJECT_NAME} PRIVATE
    glfw
    Threads::Threads    # the pool, and the thread that reads a child process
    ${CMAKE_DL_LIBS}    # on Linux, dynamic libraries and the modules a crash report names
)

# winmm gives the frame pacer its 1 ms scheduler tick. shell32, ole32 and uuid find the Documents folder. dbghelp writes a crash's minidump. synchronization lets the pool's workers sleep on a word in memory. ws2_32 is Winsock.
if(WIN32)
    target_link_libraries(${PROJECT_NAME} PRIVATE
        winmm
        shell32
        ole32
        uuid
        dbghelp
        synchronization
        ws2_32
    )
endif()

# Clang also checks the doc blocks, so a @param that names no parameter is an error.
set(_vkm_platform_warnings
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
    -Wformat=2
    -Wnon-virtual-dtor
    -Woverloaded-virtual
)
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    list(APPEND _vkm_platform_warnings -Werror=documentation)
endif()
target_compile_options(${PROJECT_NAME} PRIVATE ${_vkm_platform_warnings})

target_compile_definitions(${PROJECT_NAME} PRIVATE
    VKM_LOG_SUFFIX="VKM-PLATFORM"
)

if(VKM_PLATFORM_PROFILER)
    target_compile_definitions(${PROJECT_NAME} PRIVATE VKM_PLATFORM_PROFILER=1)
    target_link_libraries(${PROJECT_NAME} PRIVATE TracyClient)
endif()

option(VKM_PLATFORM_BUILD_TESTS "Build the vkm_platform test suite" OFF)
if(VKM_PLATFORM_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
