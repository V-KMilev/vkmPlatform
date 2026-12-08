#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

/**
 * @brief Every key, one row a key: ROW(its Key value, its name, its GLFW code's suffix), in GLFW's code order.
 *
 * A key is named by where it sits, the one a US layout prints there, whatever the layout: World 1 and World 2 are the two keys a US keyboard does not have. Its name is what a program calls it to a person and in its files: renaming one breaks every file that names it. Expanded for the enum, the names and the codes alike, so none can fall out of step with another.
 */
#define VKM_PLATFORM_KEYS(ROW)                         \
    ROW(Space,          "Space",        SPACE)         \
    ROW(Apostrophe,     "'",            APOSTROPHE)    \
    ROW(Comma,          ",",            COMMA)         \
    ROW(Minus,          "-",            MINUS)         \
    ROW(Period,         ".",            PERIOD)        \
    ROW(Slash,          "/",            SLASH)         \
    ROW(Digit0,         "0",            0)             \
    ROW(Digit1,         "1",            1)             \
    ROW(Digit2,         "2",            2)             \
    ROW(Digit3,         "3",            3)             \
    ROW(Digit4,         "4",            4)             \
    ROW(Digit5,         "5",            5)             \
    ROW(Digit6,         "6",            6)             \
    ROW(Digit7,         "7",            7)             \
    ROW(Digit8,         "8",            8)             \
    ROW(Digit9,         "9",            9)             \
    ROW(Semicolon,      ";",            SEMICOLON)     \
    ROW(Equal,          "=",            EQUAL)         \
    ROW(A,              "A",            A)             \
    ROW(B,              "B",            B)             \
    ROW(C,              "C",            C)             \
    ROW(D,              "D",            D)             \
    ROW(E,              "E",            E)             \
    ROW(F,              "F",            F)             \
    ROW(G,              "G",            G)             \
    ROW(H,              "H",            H)             \
    ROW(I,              "I",            I)             \
    ROW(J,              "J",            J)             \
    ROW(K,              "K",            K)             \
    ROW(L,              "L",            L)             \
    ROW(M,              "M",            M)             \
    ROW(N,              "N",            N)             \
    ROW(O,              "O",            O)             \
    ROW(P,              "P",            P)             \
    ROW(Q,              "Q",            Q)             \
    ROW(R,              "R",            R)             \
    ROW(S,              "S",            S)             \
    ROW(T,              "T",            T)             \
    ROW(U,              "U",            U)             \
    ROW(V,              "V",            V)             \
    ROW(W,              "W",            W)             \
    ROW(X,              "X",            X)             \
    ROW(Y,              "Y",            Y)             \
    ROW(Z,              "Z",            Z)             \
    ROW(LeftBracket,    "[",            LEFT_BRACKET)  \
    ROW(Backslash,      "\\",           BACKSLASH)     \
    ROW(RightBracket,   "]",            RIGHT_BRACKET) \
    ROW(GraveAccent,    "`",            GRAVE_ACCENT)  \
    ROW(World1,         "World 1",      WORLD_1)       \
    ROW(World2,         "World 2",      WORLD_2)       \
    ROW(Escape,         "Escape",       ESCAPE)        \
    ROW(Enter,          "Enter",        ENTER)         \
    ROW(Tab,            "Tab",          TAB)           \
    ROW(Backspace,      "Backspace",    BACKSPACE)     \
    ROW(Insert,         "Insert",       INSERT)        \
    ROW(Delete,         "Delete",       DELETE)        \
    ROW(Right,          "Right",        RIGHT)         \
    ROW(Left,           "Left",         LEFT)          \
    ROW(Down,           "Down",         DOWN)          \
    ROW(Up,             "Up",           UP)            \
    ROW(PageUp,         "Page Up",      PAGE_UP)       \
    ROW(PageDown,       "Page Down",    PAGE_DOWN)     \
    ROW(Home,           "Home",         HOME)          \
    ROW(End,            "End",          END)           \
    ROW(CapsLock,       "Caps Lock",    CAPS_LOCK)     \
    ROW(ScrollLock,     "Scroll Lock",  SCROLL_LOCK)   \
    ROW(NumLock,        "Num Lock",     NUM_LOCK)      \
    ROW(PrintScreen,    "Print Screen", PRINT_SCREEN)  \
    ROW(Pause,          "Pause",        PAUSE)         \
    ROW(F1,             "F1",           F1)            \
    ROW(F2,             "F2",           F2)            \
    ROW(F3,             "F3",           F3)            \
    ROW(F4,             "F4",           F4)            \
    ROW(F5,             "F5",           F5)            \
    ROW(F6,             "F6",           F6)            \
    ROW(F7,             "F7",           F7)            \
    ROW(F8,             "F8",           F8)            \
    ROW(F9,             "F9",           F9)            \
    ROW(F10,            "F10",          F10)           \
    ROW(F11,            "F11",          F11)           \
    ROW(F12,            "F12",          F12)           \
    ROW(F13,            "F13",          F13)           \
    ROW(F14,            "F14",          F14)           \
    ROW(F15,            "F15",          F15)           \
    ROW(F16,            "F16",          F16)           \
    ROW(F17,            "F17",          F17)           \
    ROW(F18,            "F18",          F18)           \
    ROW(F19,            "F19",          F19)           \
    ROW(F20,            "F20",          F20)           \
    ROW(F21,            "F21",          F21)           \
    ROW(F22,            "F22",          F22)           \
    ROW(F23,            "F23",          F23)           \
    ROW(F24,            "F24",          F24)           \
    ROW(F25,            "F25",          F25)           \
    ROW(Keypad0,        "Keypad 0",     KP_0)          \
    ROW(Keypad1,        "Keypad 1",     KP_1)          \
    ROW(Keypad2,        "Keypad 2",     KP_2)          \
    ROW(Keypad3,        "Keypad 3",     KP_3)          \
    ROW(Keypad4,        "Keypad 4",     KP_4)          \
    ROW(Keypad5,        "Keypad 5",     KP_5)          \
    ROW(Keypad6,        "Keypad 6",     KP_6)          \
    ROW(Keypad7,        "Keypad 7",     KP_7)          \
    ROW(Keypad8,        "Keypad 8",     KP_8)          \
    ROW(Keypad9,        "Keypad 9",     KP_9)          \
    ROW(KeypadDecimal,  "Keypad .",     KP_DECIMAL)    \
    ROW(KeypadDivide,   "Keypad /",     KP_DIVIDE)     \
    ROW(KeypadMultiply, "Keypad *",     KP_MULTIPLY)   \
    ROW(KeypadSubtract, "Keypad -",     KP_SUBTRACT)   \
    ROW(KeypadAdd,      "Keypad +",     KP_ADD)        \
    ROW(KeypadEnter,    "Keypad Enter", KP_ENTER)      \
    ROW(KeypadEqual,    "Keypad =",     KP_EQUAL)      \
    ROW(LeftShift,      "Left Shift",   LEFT_SHIFT)    \
    ROW(LeftControl,    "Left Ctrl",    LEFT_CONTROL)  \
    ROW(LeftAlt,        "Left Alt",     LEFT_ALT)      \
    ROW(LeftSuper,      "Left Super",   LEFT_SUPER)    \
    ROW(RightShift,     "Right Shift",  RIGHT_SHIFT)   \
    ROW(RightControl,   "Right Ctrl",   RIGHT_CONTROL) \
    ROW(RightAlt,       "Right Alt",    RIGHT_ALT)     \
    ROW(RightSuper,     "Right Super",  RIGHT_SUPER)   \
    ROW(Menu,           "Menu",         MENU)

/// Every mouse button, as VKM_PLATFORM_KEYS lists the keys: the three every mouse has, then the rest by number.
#define VKM_PLATFORM_BUTTONS(ROW)        \
    ROW(Left,    "Left mouse",   LEFT)   \
    ROW(Right,   "Right mouse",  RIGHT)  \
    ROW(Middle,  "Middle mouse", MIDDLE) \
    ROW(Button4, "Mouse 4",      4)      \
    ROW(Button5, "Mouse 5",      5)      \
    ROW(Button6, "Mouse 6",      6)      \
    ROW(Button7, "Mouse 7",      7)      \
    ROW(Button8, "Mouse 8",      8)

namespace Vkm::Platform {

/// A keyboard key, as VKM_PLATFORM_KEYS lists it.
enum class Key : uint8_t {
#define VKM_PLATFORM_KEY_VALUE(key, name, code) key,
    VKM_PLATFORM_KEYS(VKM_PLATFORM_KEY_VALUE)
#undef VKM_PLATFORM_KEY_VALUE
    Count
};

/// A mouse button, as VKM_PLATFORM_BUTTONS lists it.
enum class MouseButton : uint8_t {
#define VKM_PLATFORM_BUTTON_VALUE(button, name, code) button,
    VKM_PLATFORM_BUTTONS(VKM_PLATFORM_BUTTON_VALUE)
#undef VKM_PLATFORM_BUTTON_VALUE
    Count
};

/// What @p key is called: "W", "Left Shift", "Keypad Enter"; a key past the last is a caller's error.
std::string_view name(Key key);

/// What @p button is called: "Left mouse", "Mouse 4"; a button past the last is a caller's error.
std::string_view name(MouseButton button);

/// The key name() calls @p text, matched exactly; nothing when none is.
std::optional<Key> keyNamed(std::string_view text);

/// The mouse button name() calls @p text, matched exactly; nothing when none is.
std::optional<MouseButton> buttonNamed(std::string_view text);

} // namespace Vkm::Platform
