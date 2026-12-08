// The keys and buttons: their names, and GLFW's codes read as the platform's own.

#include <climits>
#include <cstddef>
#include <cstdlib>
#include <optional>
#include <set>
#include <string_view>
#include <utility>
#include <vector>

#include "vkm_log/assert.h"

#include "vkm_platform/detail/glfw_codes.h"
#include "vkm_platform/glfw_api.h"
#include "vkm_platform/input/key.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"

using Vkm::Platform::Key;
using Vkm::Platform::MouseButton;
using Vkm::Platform::buttonNamed;
using Vkm::Platform::keyFromGlfw;
using Vkm::Platform::keyNamed;
using Vkm::Platform::mouseButtonFromGlfw;
using Vkm::Platform::name;

TEST("each key and button has a name of its own, which reads back as it") {
    std::set<std::string_view> names;
    int unread = 0;
    for (size_t at = 0; at < static_cast<size_t>(Key::Count); ++at) {
        const auto key = static_cast<Key>(at);
        names.insert(name(key));
        unread += keyNamed(name(key)) != std::optional<Key>(key);
    }
    for (size_t at = 0; at < static_cast<size_t>(MouseButton::Count); ++at) {
        const auto button = static_cast<MouseButton>(at);
        names.insert(name(button));
        unread += buttonNamed(name(button)) != std::optional<MouseButton>(button);
    }
    CHECK(unread == 0);
    CHECK(names.size() == static_cast<size_t>(Key::Count) + static_cast<size_t>(MouseButton::Count));
    CHECK(names.count("") == 0u);
}

TEST("every key and button is called the word a person reads and a file holds, matched exactly") {
    // Every key and button once, by what it is: a name changed in the list breaks every file that holds it.
    const std::vector<std::pair<Key, std::string_view>> keys = {
        {Key::Space, "Space"}, {Key::Apostrophe, "'"}, {Key::Comma, ","}, {Key::Minus, "-"}, {Key::Period, "."}, {Key::Slash, "/"},
        {Key::Digit0, "0"}, {Key::Digit1, "1"}, {Key::Digit2, "2"}, {Key::Digit3, "3"}, {Key::Digit4, "4"}, {Key::Digit5, "5"}, {Key::Digit6, "6"}, {Key::Digit7, "7"}, {Key::Digit8, "8"}, {Key::Digit9, "9"},
        {Key::Semicolon, ";"}, {Key::Equal, "="},
        {Key::A, "A"}, {Key::B, "B"}, {Key::C, "C"}, {Key::D, "D"}, {Key::E, "E"}, {Key::F, "F"}, {Key::G, "G"}, {Key::H, "H"}, {Key::I, "I"}, {Key::J, "J"}, {Key::K, "K"}, {Key::L, "L"}, {Key::M, "M"},
        {Key::N, "N"}, {Key::O, "O"}, {Key::P, "P"}, {Key::Q, "Q"}, {Key::R, "R"}, {Key::S, "S"}, {Key::T, "T"}, {Key::U, "U"}, {Key::V, "V"}, {Key::W, "W"}, {Key::X, "X"}, {Key::Y, "Y"}, {Key::Z, "Z"},
        {Key::LeftBracket, "["}, {Key::Backslash, "\\"}, {Key::RightBracket, "]"}, {Key::GraveAccent, "`"},
        {Key::World1, "World 1"}, {Key::World2, "World 2"},
        {Key::Escape, "Escape"}, {Key::Enter, "Enter"}, {Key::Tab, "Tab"}, {Key::Backspace, "Backspace"}, {Key::Insert, "Insert"}, {Key::Delete, "Delete"},
        {Key::Right, "Right"}, {Key::Left, "Left"}, {Key::Down, "Down"}, {Key::Up, "Up"}, {Key::PageUp, "Page Up"}, {Key::PageDown, "Page Down"}, {Key::Home, "Home"}, {Key::End, "End"},
        {Key::CapsLock, "Caps Lock"}, {Key::ScrollLock, "Scroll Lock"}, {Key::NumLock, "Num Lock"}, {Key::PrintScreen, "Print Screen"}, {Key::Pause, "Pause"},
        {Key::F1, "F1"}, {Key::F2, "F2"}, {Key::F3, "F3"}, {Key::F4, "F4"}, {Key::F5, "F5"}, {Key::F6, "F6"}, {Key::F7, "F7"}, {Key::F8, "F8"}, {Key::F9, "F9"}, {Key::F10, "F10"}, {Key::F11, "F11"}, {Key::F12, "F12"}, {Key::F13, "F13"},
        {Key::F14, "F14"}, {Key::F15, "F15"}, {Key::F16, "F16"}, {Key::F17, "F17"}, {Key::F18, "F18"}, {Key::F19, "F19"}, {Key::F20, "F20"}, {Key::F21, "F21"}, {Key::F22, "F22"}, {Key::F23, "F23"}, {Key::F24, "F24"}, {Key::F25, "F25"},
        {Key::Keypad0, "Keypad 0"}, {Key::Keypad1, "Keypad 1"}, {Key::Keypad2, "Keypad 2"}, {Key::Keypad3, "Keypad 3"}, {Key::Keypad4, "Keypad 4"}, {Key::Keypad5, "Keypad 5"}, {Key::Keypad6, "Keypad 6"}, {Key::Keypad7, "Keypad 7"}, {Key::Keypad8, "Keypad 8"}, {Key::Keypad9, "Keypad 9"},
        {Key::KeypadDecimal, "Keypad ."}, {Key::KeypadDivide, "Keypad /"}, {Key::KeypadMultiply, "Keypad *"}, {Key::KeypadSubtract, "Keypad -"}, {Key::KeypadAdd, "Keypad +"}, {Key::KeypadEnter, "Keypad Enter"}, {Key::KeypadEqual, "Keypad ="},
        {Key::LeftShift, "Left Shift"}, {Key::LeftControl, "Left Ctrl"}, {Key::LeftAlt, "Left Alt"}, {Key::LeftSuper, "Left Super"},
        {Key::RightShift, "Right Shift"}, {Key::RightControl, "Right Ctrl"}, {Key::RightAlt, "Right Alt"}, {Key::RightSuper, "Right Super"}, {Key::Menu, "Menu"},
    };
    const std::vector<std::pair<MouseButton, std::string_view>> buttons = {
        {MouseButton::Left, "Left mouse"}, {MouseButton::Right, "Right mouse"}, {MouseButton::Middle, "Middle mouse"},
        {MouseButton::Button4, "Mouse 4"}, {MouseButton::Button5, "Mouse 5"}, {MouseButton::Button6, "Mouse 6"}, {MouseButton::Button7, "Mouse 7"}, {MouseButton::Button8, "Mouse 8"},
    };
    std::set<Key> listedKeys;
    for (const auto& [key, word] : keys) {
        CHECK(listedKeys.insert(key).second);
        CHECK(name(key) == word);
    }
    std::set<MouseButton> listedButtons;
    for (const auto& [button, word] : buttons) {
        CHECK(listedButtons.insert(button).second);
        CHECK(name(button) == word);
    }
    CHECK(listedKeys.size() == static_cast<size_t>(Key::Count));
    CHECK(listedButtons.size() == static_cast<size_t>(MouseButton::Count));

    CHECK(keyNamed("Left Shift") == std::optional<Key>(Key::LeftShift));
    CHECK(buttonNamed("Middle mouse") == std::optional<MouseButton>(MouseButton::Middle));
    for (const std::string_view unknown : {"", "w", "Left Control", "Space ", "Left mouse"}) {
        CHECK(!keyNamed(unknown).has_value());
    }
    CHECK(!buttonNamed("W").has_value());
}

TEST("a key or button past the last has no name: it stops the program, or without asserts is said") {
    using Vkm::Test::Ended;
    const Ended key      = Vkm::Test::inChild([] { if (!name(Key::Count).empty()) std::exit(1); });
    const Ended button   = Vkm::Test::inChild([] { if (!name(MouseButton::Count).empty()) std::exit(1); });
    const Ended expected = Vkm::Log::ASSERTS ? Ended::Stopped : Ended::Returned;
    CHECK(key == expected);
    CHECK(button == expected);
    if (!Vkm::Log::ASSERTS) CHECK(Vkm::Test::countInLog("no key or button is numbered") == 2);
}

TEST("each key has exactly one GLFW code, and a code GLFW gives no key reads as none") {
    std::vector<int> codes(static_cast<size_t>(Key::Count), 0);
    for (int code = -1; code <= GLFW_KEY_LAST + 64; ++code) {
        if (const std::optional<Key> key = keyFromGlfw(code)) ++codes[static_cast<size_t>(*key)];
    }
    int unmapped = 0;
    int twice    = 0;
    for (const int count : codes) {
        unmapped += count == 0;
        twice += count > 1;
    }
    CHECK(unmapped == 0);
    CHECK(twice == 0);

    CHECK(keyFromGlfw(GLFW_KEY_SPACE) == std::optional<Key>(Key::Space));
    CHECK(keyFromGlfw(GLFW_KEY_A) == std::optional<Key>(Key::A));
    CHECK(keyFromGlfw(GLFW_KEY_WORLD_2) == std::optional<Key>(Key::World2));
    CHECK(keyFromGlfw(GLFW_KEY_ESCAPE) == std::optional<Key>(Key::Escape));
    CHECK(keyFromGlfw(GLFW_KEY_F25) == std::optional<Key>(Key::F25));
    CHECK(keyFromGlfw(GLFW_KEY_KP_EQUAL) == std::optional<Key>(Key::KeypadEqual));
    CHECK(keyFromGlfw(GLFW_KEY_MENU) == std::optional<Key>(Key::Menu));
    for (const int code : {GLFW_KEY_UNKNOWN, 0, 31, 33, GLFW_KEY_LAST + 1, 1000, INT_MIN, INT_MAX}) {
        CHECK(!keyFromGlfw(code).has_value());
    }
}

TEST("each mouse button has exactly one GLFW code, and a code GLFW gives no button reads as none") {
    CHECK(mouseButtonFromGlfw(GLFW_MOUSE_BUTTON_LEFT) == std::optional<MouseButton>(MouseButton::Left));
    CHECK(mouseButtonFromGlfw(GLFW_MOUSE_BUTTON_RIGHT) == std::optional<MouseButton>(MouseButton::Right));
    CHECK(mouseButtonFromGlfw(GLFW_MOUSE_BUTTON_MIDDLE) == std::optional<MouseButton>(MouseButton::Middle));
    CHECK(mouseButtonFromGlfw(GLFW_MOUSE_BUTTON_4) == std::optional<MouseButton>(MouseButton::Button4));
    CHECK(mouseButtonFromGlfw(GLFW_MOUSE_BUTTON_8) == std::optional<MouseButton>(MouseButton::Button8));
    std::vector<int> codes(static_cast<size_t>(MouseButton::Count), 0);
    for (int code = -1; code <= GLFW_MOUSE_BUTTON_LAST + 8; ++code) {
        if (const auto button = mouseButtonFromGlfw(code)) ++codes[static_cast<size_t>(*button)];
    }
    CHECK(codes == std::vector<int>(static_cast<size_t>(MouseButton::Count), 1));
    CHECK(!mouseButtonFromGlfw(-1).has_value());
    CHECK(!mouseButtonFromGlfw(GLFW_MOUSE_BUTTON_LAST + 1).has_value());
}
