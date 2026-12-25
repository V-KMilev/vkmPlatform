#include "vkm_platform/detail/glfw_codes.h"

#include <algorithm>
#include <cstddef>
#include <iterator>

#include "vkm_platform/glfw_api.h"

namespace Vkm::Platform {

namespace {

constexpr int KEY_CODES[] = {
#define VKM_PLATFORM_KEY_CODE(key, name, code) GLFW_KEY_##code,
    VKM_PLATFORM_KEYS(VKM_PLATFORM_KEY_CODE)
#undef VKM_PLATFORM_KEY_CODE
};  ///< Indexed by the Key's value.

constexpr int BUTTON_CODES[] = {
#define VKM_PLATFORM_BUTTON_CODE(button, name, code) GLFW_MOUSE_BUTTON_##code,
    VKM_PLATFORM_BUTTONS(VKM_PLATFORM_BUTTON_CODE)
#undef VKM_PLATFORM_BUTTON_CODE
};  ///< Indexed by the MouseButton's value.

template<size_t N>
constexpr bool risesTo(const int (&codes)[N], int last) {
    for (size_t i = 1; i < N; ++i) {
        if (codes[i] <= codes[i - 1]) return false;
    }
    return codes[N - 1] == last;
}

// fromGlfw() finds a code by bisection, so the codes must rise. The last must be GLFW's last, so a GLFW that adds a key or button after it fails to compile until that has a row.
static_assert(risesTo(KEY_CODES, GLFW_KEY_LAST), "VKM_PLATFORM_KEYS in GLFW's code order, to its last key");
static_assert(
    risesTo(BUTTON_CODES, GLFW_MOUSE_BUTTON_LAST),
    "VKM_PLATFORM_BUTTONS in GLFW's code order, to its last button"
);

template<typename Control, size_t N>
std::optional<Control> fromGlfw(const int (&codes)[N], int code) {
    const int* found = std::lower_bound(std::begin(codes), std::end(codes), code);
    if (found == std::end(codes) || *found != code) return std::nullopt;
    return static_cast<Control>(found - std::begin(codes));
}

} // namespace

std::optional<Key> keyFromGlfw(int code) {
    return fromGlfw<Key>(KEY_CODES, code);
}

std::optional<MouseButton> mouseButtonFromGlfw(int code) {
    return fromGlfw<MouseButton>(BUTTON_CODES, code);
}

} // namespace Vkm::Platform
