#pragma once

#include <optional>

#include "vkm_platform/input/key.h"

namespace Vkm::Platform {

/// The key GLFW reports as @p code, or nothing for a code no key has, such as GLFW_KEY_UNKNOWN.
std::optional<Key> keyFromGlfw(int code);

/// The mouse button GLFW reports as @p code, or nothing for a code no button has.
std::optional<MouseButton> mouseButtonFromGlfw(int code);

} // namespace Vkm::Platform
