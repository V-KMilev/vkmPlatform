# Builds vkm_platform and its suite alone, as CI does, with the targets that a consumer adds first.
#
#   cmake -S ci -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
#   cmake --build build
#   ctest --test-dir build --output-on-failure
cmake_minimum_required(VERSION 3.28)
# C is for GLFW.
project(vkm_platform_ci LANGUAGES C CXX)
# CMake would use GNU's dialect by default, and an extension used by mistake would not show.
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)
FetchContent_Declare(vkmTest
    GIT_REPOSITORY https://github.com/V-KMilev/vkmTest.git
    GIT_TAG        0e87a0f1e0703bf080d59c6abbe62cee4da410ef # v1.0.0
)
FetchContent_Declare(vkmLog
    GIT_REPOSITORY https://github.com/V-KMilev/vkmLog.git
    GIT_TAG        6c7e2ce37d6760f6d01238a728cc0a0b1e5bae20 # v1.0.0
)
# vkmLog reads this when it is added.
set(VKM_LOG_ASSERTS ON CACHE BOOL "Every VKM_ASSERT on, unless a run asks for a build without them")
FetchContent_MakeAvailable(vkmTest vkmLog)

enable_testing()
set(VKM_PLATFORM_BUILD_TESTS ON)
add_subdirectory(.. vkm_platform)

# A warning in the library or its suite fails the build. A warning in code they vendor or fetch does not.
foreach(_dir .. ../tests)
    get_property(_targets DIRECTORY ${_dir} PROPERTY BUILDSYSTEM_TARGETS)
    set_property(TARGET ${_targets} PROPERTY COMPILE_WARNING_AS_ERROR ON)
endforeach()
