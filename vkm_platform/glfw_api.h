#pragma once

// The only way to GLFW's headers. On Windows it brings the Windows headers through windows_api.h, and glfwGetWin32Window. It brings no GL header. It compiles only in code that links glfw itself.

#include "vkm_platform/windows_api.h"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#if defined(_WIN32)
    #define GLFW_EXPOSE_NATIVE_WIN32
    #include <GLFW/glfw3native.h>
#endif
