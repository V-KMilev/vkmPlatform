#pragma once

// The only way to GLFW's header. It brings the Windows headers through windows_api.h and no GL header. It compiles only in code that links glfw itself.

#include "vkm_platform/windows_api.h"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
