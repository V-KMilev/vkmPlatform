#define VKM_LOG_CATEGORY "INPUT"

#include "vkm_platform/input/key.h"

#include <cstddef>

#include "vkm_log/assert.h"

namespace Vkm::Platform {

namespace {

#define VKM_PLATFORM_NAME(control, name, code) name,
constexpr std::string_view KEY_NAMES[]    = {VKM_PLATFORM_KEYS(VKM_PLATFORM_NAME)};     ///< Each key's name, by its value.
constexpr std::string_view BUTTON_NAMES[] = {VKM_PLATFORM_BUTTONS(VKM_PLATFORM_NAME)};  ///< Each button's name, by its value.
#undef VKM_PLATFORM_NAME

template<typename Control, size_t N>
std::string_view nameIn(const std::string_view (&names)[N], Control control) {
    const auto at = static_cast<size_t>(control);
    if (!VKM_GUARD(at < N, "no key or button is numbered %zu", at)) return {};
    return names[at];
}

template<typename Control, size_t N>
std::optional<Control> namedIn(const std::string_view (&names)[N], std::string_view text) {
    for (size_t at = 0; at < N; ++at) {
        if (names[at] == text) return static_cast<Control>(at);
    }
    return std::nullopt;
}

} // namespace

std::string_view name(Key key) {
    return nameIn(KEY_NAMES, key);
}

std::string_view name(MouseButton button) {
    return nameIn(BUTTON_NAMES, button);
}

std::optional<Key> keyNamed(std::string_view text) {
    return namedIn<Key>(KEY_NAMES, text);
}

std::optional<MouseButton> buttonNamed(std::string_view text) {
    return namedIn<MouseButton>(BUTTON_NAMES, text);
}

} // namespace Vkm::Platform
