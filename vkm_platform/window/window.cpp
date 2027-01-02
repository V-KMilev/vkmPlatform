#define VKM_LOG_CATEGORY "WINDOW"

#include "vkm_platform/window/window.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

#include "vkm_log/assert.h"
#include "vkm_log/logger.h"

#include "vkm_platform/glfw_api.h"

#include "vkm_platform/detail/glfw_codes.h"
#include "vkm_platform/input/input_state.h"

namespace Vkm::Platform {

namespace {

constexpr const char* MODE_NAMES[] = {"Fullscreen", "Borderless", "Windowed"};  ///< Indexed by the WindowMode's value.
static_assert(std::size(MODE_NAMES) == static_cast<size_t>(WindowMode::Count));

bool g_open = false;  ///< The whole process shares one GLFW, so a second window's end would close the first. Main thread only.

std::mutex            g_refusalsMutex;
std::set<std::string> g_refusals;  ///< Every refusal already logged: GLFW's by its code and text, the window's own by name. Guarded by g_refusalsMutex.

bool firstRefusal(const std::string& refusal) {
    std::lock_guard<std::mutex> lock(g_refusalsMutex);
    return g_refusals.insert(refusal).second;
}

void logGlfwError(int code, const char* description) {
    if (!firstRefusal(std::to_string(code) + description)) return;
    LOG_WARNING("GLFW refused (0x%x): %s", code, description);
}

Window& owner(GLFWwindow* window) {
    return *static_cast<Window*>(glfwGetWindowUserPointer(window));
}

GLFWmonitor* getCurrentMonitor(GLFWwindow* window) {
    if (GLFWmonitor* own = glfwGetWindowMonitor(window)) return own;

    int windowX, windowY, windowWidth, windowHeight;
    glfwGetWindowPos(window, &windowX, &windowY);
    glfwGetWindowSize(window, &windowWidth, &windowHeight);

    int monitorCount;
    GLFWmonitor** monitors = glfwGetMonitors(&monitorCount);

    GLFWmonitor* bestMonitor = nullptr;
    int bestOverlap = 0;

    for (int i = 0; i < monitorCount; i++) {
        // A display unplugged since the last poll still has a handle, but no video mode.
        const GLFWvidmode* mode = glfwGetVideoMode(monitors[i]);
        if (!mode) continue;

        int monitorX, monitorY;
        glfwGetMonitorPos(monitors[i], &monitorX, &monitorY);

        const int overlapRight  = std::min(windowX + windowWidth, monitorX + mode->width);
        const int overlapBottom = std::min(windowY + windowHeight, monitorY + mode->height);
        int overlapX = std::max(0, overlapRight - std::max(windowX, monitorX));
        int overlapY = std::max(0, overlapBottom - std::max(windowY, monitorY));
        int overlap  = overlapX * overlapY;

        if (overlap > bestOverlap) {
            bestOverlap = overlap;
            bestMonitor = monitors[i];
        }
    }

    return bestMonitor ? bestMonitor : glfwGetPrimaryMonitor();
}

struct Placement {
    GLFWmonitor* monitor     = nullptr;  ///< The monitor that the window fills. Null for a windowed one, which is maximized with its frame inside this rectangle.
    int          x           = 0;        ///< In screen coordinates. A window that fills its monitor leaves it at 0.
    int          y           = 0;
    int          width       = 0;
    int          height      = 0;
    int          refreshRate = 0;        ///< In Hz, or 0 for a windowed one.
};

std::optional<Placement> placement(GLFWmonitor* monitor, WindowMode mode) {
    const GLFWvidmode* shown = monitor ? glfwGetVideoMode(monitor) : nullptr;
    if (!shown) return std::nullopt;

    Placement placed;
    if (mode == WindowMode::Windowed) {
        glfwGetMonitorWorkarea(monitor, &placed.x, &placed.y, &placed.width, &placed.height);
    } else {
        placed.monitor     = monitor;
        placed.width       = shown->width;
        placed.height      = shown->height;
        placed.refreshRate = shown->refreshRate;
    }
    return placed;
}

void maximizeWithin(GLFWwindow* window, const Placement& area) {
    // Leave fullscreen first, so the frame size read below is a window's. Then fill the area and maximize (docs/how-it-works.md, "The window").
    glfwSetWindowMonitor(window, nullptr, area.x, area.y, area.width, area.height, 0);
    int left = 0, top = 0, right = 0, bottom = 0;
    // On X11 GLFW asks the window manager for the frame of a window that does not show, and it can wait forever for the answer.
    const bool known = glfwGetPlatform() != GLFW_PLATFORM_X11 || glfwGetWindowAttrib(window, GLFW_VISIBLE);
    if (known) glfwGetWindowFrameSize(window, &left, &top, &right, &bottom);

    const int contentX      = area.x + left;
    const int contentY      = area.y + top;
    const int contentWidth  = area.width - left - right;
    const int contentHeight = area.height - top - bottom;
    glfwSetWindowMonitor(window, nullptr, contentX, contentY, contentWidth, contentHeight, 0);
    glfwMaximizeWindow(window);
}

// Fullscreen and Borderless differ only in this. On Windows GLFW lays a window over all others when it takes a monitor, but not when it changes mode on the same one. GLFW_FLOATING, its own switch for that, leaves out a window that has a monitor.
void setAmongOthers(GLFWwindow* window, WindowMode mode) {
    const bool stays = mode == WindowMode::Borderless;
    glfwSetWindowAttrib(window, GLFW_AUTO_ICONIFY, stays ? GLFW_FALSE : GLFW_TRUE);
#if defined(_WIN32)
    if (glfwGetPlatform() != GLFW_PLATFORM_WIN32) return;
    const HWND after = stays ? HWND_NOTOPMOST : HWND_TOPMOST;
    const BOOL set   = SetWindowPos(glfwGetWin32Window(window), after, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    if (!set && firstRefusal("cover")) {
        LOG_WARNING("Windows refused to change whether other windows can lie over this one (error %lu)", GetLastError());
    }
#endif
}

} // namespace

Window::Window(
    const std::string& title,
    WindowMode mode,
    std::unique_ptr<WindowSurface> surface
) : m_mode(mode) {
    if (!surface) {
        VKM_ASSERT(false, "a Window with no surface");
        throw std::runtime_error("A window needs the surface a renderer draws through");
    }
    if (mode == WindowMode::Count) {
        VKM_ASSERT(false, "WindowMode::Count names no mode");
        throw std::runtime_error("WindowMode::Count names no mode to open a window in");
    }
    if (g_open) {
        VKM_ASSERT(false, "a second Window while one is open");
        throw std::runtime_error("A window is already open: GLFW holds one at a time");
    }

    // So that a second failed attempt is logged too.
    {
        std::lock_guard<std::mutex> lock(g_refusalsMutex);
        g_refusals.clear();
    }
    // GLFW logs nothing itself.
    glfwSetErrorCallback(logGlfwError);
    if (!glfwInit()) throw std::runtime_error("Failed to initialize GLFW");

    try {
        open(title, std::move(surface));
    } catch (...) {
        // This also destroys a window already made, which the surface has let go of by now.
        glfwTerminate();
        throw;
    }
    g_open = true;
    LOG_INFO("Opened the window '%s' (refresh %dHz)", title.c_str(), m_refreshRate);
}

Window::~Window() {
    // The surface goes first, because what it holds belongs to the window.
    m_surface.reset();
    glfwDestroyWindow(m_handle);
    glfwTerminate();
    g_open = false;
    LOG_INFO("Closed the window");
}

void Window::open(const std::string& title, std::unique_ptr<WindowSurface> surface) {
    const std::string requested = surface->hint();

    const std::optional<Placement> placed = placement(glfwGetPrimaryMonitor(), m_mode);
    if (!placed) throw std::runtime_error("Failed to create window: the primary monitor shows no video mode");

    // Hidden, so it shows nowhere before it is placed. One that fills its monitor keeps the refresh rate. GLFW keeps a hint for every later window, so both are put back.
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    glfwWindowHint(GLFW_REFRESH_RATE, placed->refreshRate);
    m_handle = glfwCreateWindow(placed->width, placed->height, title.c_str(), placed->monitor, nullptr);
    glfwWindowHint(GLFW_VISIBLE, GLFW_TRUE);
    glfwWindowHint(GLFW_REFRESH_RATE, GLFW_DONT_CARE);

    if (!m_handle) throw std::runtime_error("Failed to create window (requested " + requested + ")");

    // When attach() throws, the surface is destroyed as the throw leaves this function, before the constructor's glfwTerminate() destroys the window.
    surface->attach(m_handle);
    m_surface = std::move(surface);

    glfwGetFramebufferSize(m_handle, &m_width, &m_height);

    // The callbacks below read it.
    glfwSetWindowUserPointer(m_handle, this);

    // The framebuffer's size also changes with the DPI, when the window's does not.
    glfwSetFramebufferSizeCallback(m_handle, [](GLFWwindow* w, int width, int height) {
        Window& window = owner(w);
        window.m_width  = width;
        window.m_height = height;
    });

    // Kept by callback, because on X11 asking for it is a round trip to the server.
    glfwGetWindowSize(m_handle, &m_windowWidth, nullptr);
    glfwSetWindowSizeCallback(m_handle, [](GLFWwindow* w, int width, int) {
        owner(w).m_windowWidth = width;
    });
    m_minimized = glfwGetWindowAttrib(m_handle, GLFW_ICONIFIED) != 0;
    glfwSetWindowIconifyCallback(m_handle, [](GLFWwindow* w, int minimized) {
        owner(w).m_minimized = minimized != 0;
    });
    m_focused = glfwGetWindowAttrib(m_handle, GLFW_FOCUSED) != 0;
    glfwSetWindowFocusCallback(m_handle, [](GLFWwindow* w, int focused) {
        Window& window = owner(w);
        window.m_focused = focused != 0;
        if (focused) window.m_refocused = true;
    });

    glfwSetWindowCloseCallback(m_handle, [](GLFWwindow* w) { owner(w).m_closeHeard = true; });

    glfwSetKeyCallback(m_handle, [](GLFWwindow* w, int code, int, int action, int) {
        Window& window = owner(w);
        const std::optional<Key> key = keyFromGlfw(code);
        const bool down = action == GLFW_PRESS || action == GLFW_REPEAT;
        if (!key) return;
        if (window.m_input) window.m_input->setKey(*key, down);
        else                window.m_keysBetween.emplace_back(*key, down);
    });

    glfwSetCharCallback(m_handle, [](GLFWwindow* w, unsigned int codepoint) {
        if (InputState* input = owner(w).m_input) input->addText(static_cast<char32_t>(codepoint));
    });

    // A callback sees a click that is pressed and released between two polls; asking for the button's state would miss it.
    glfwSetMouseButtonCallback(m_handle, [](GLFWwindow* w, int code, int action, int) {
        Window& window = owner(w);
        const std::optional<MouseButton> button = mouseButtonFromGlfw(code);
        const bool down = action == GLFW_PRESS;
        if (!button) return;
        if (window.m_input) window.m_input->setButton(*button, down);
        else                window.m_buttonsBetween.emplace_back(*button, down);
    });

    glfwSetScrollCallback(m_handle, [](GLFWwindow* w, double, double yOffset) {
        if (InputState* input = owner(w).m_input) input->addScroll(yOffset);
    });

    glfwSetCursorPosCallback(m_handle, [](GLFWwindow* w, double x, double y) {
        Window& window = owner(w);
        window.m_cursorX = x;
        window.m_cursorY = y;
    });

    glfwSetDropCallback(m_handle, [](GLFWwindow* w, int count, const char** paths) {
        if (InputState* input = owner(w).m_input) {
            for (int i = 0; i < count; ++i) input->addDroppedFile(paths[i]);
        }
    });

    // GLFW reports no position when the cursor leaves, and its last one is still inside the window.
    glfwSetCursorEnterCallback(m_handle, [](GLFWwindow* w, int entered) {
        Window& window = owner(w);
        if (!entered) glfwGetCursorPos(w, &window.m_cursorX, &window.m_cursorY);
    });

    // A moved window may be on another monitor.
    glfwSetWindowPosCallback(m_handle, [](GLFWwindow* w, int, int) { owner(w).readMonitor(); });

    // GLFW shows a window that fills its monitor as it makes it. A windowed one is placed first and then shown.
    if (placed->monitor) {
        setAmongOthers(m_handle, m_mode);
    } else {
        maximizeWithin(m_handle, *placed);
        glfwShowWindow(m_handle);
    }

    // GLFW reads the mouse itself only while the cursor is Disabled.
    if (glfwRawMouseMotionSupported()) glfwSetInputMode(m_handle, GLFW_RAW_MOUSE_MOTION, GLFW_TRUE);

    // This also gives the first poll its starting pointer position.
    applyCursor();

    readMonitor();
}

void Window::poll(InputState& input) {
    if (std::exchange(m_warped, false)) input.warpTo(m_cursorX, m_cursorY);

    pollInto(input);
    input.moveTo(m_cursorX, m_cursorY);
    m_closeClicked = std::exchange(m_closeHeard, false);
}

void Window::pump(InputState& input) {
    pollInto(input);
    // Pointer movement during a pump is not a frame's step, so the next poll measures from here.
    input.warpTo(m_cursorX, m_cursorY);
    m_warped = false;
}

void Window::pollInto(InputState& input) {
    for (const auto& [key, down] : m_keysBetween) input.setKey(key, down);
    for (const auto& [button, down] : m_buttonsBetween) input.setButton(button, down);
    m_keysBetween.clear();
    m_buttonsBetween.clear();

    const std::pair<int, int> before(m_width, m_height);
    m_input = &input;
    glfwPollEvents();
    m_input = nullptr;

    // GLFW takes a window off a monitor that is disconnected and leaves it framed. On Windows it also leaves one as it is when the desktop changes its resolution behind it. A minimized one waits until it is restored, because taking a monitor would show it.
    const bool lost      = glfwGetWindowMonitor(m_handle) == nullptr;
    const bool refocused = std::exchange(m_refocused, false);
    if (m_mode != WindowMode::Windowed && (lost || refocused) && !m_minimized) place(m_mode);

    // A window that is dragged larger has another size in every poll, and the first one is read before the desktop has placed the window.
    const std::pair<int, int> size(m_width, m_height);
    if (size == before && size != m_loggedSize && !m_minimized) {
        m_loggedSize = size;
        LOG_INFO("Size -> %dx%d", m_width, m_height);
    }
}

void Window::present() {
    m_surface->present(m_handle);
}

void Window::readMonitor() {
    GLFWmonitor* monitor    = getCurrentMonitor(m_handle);
    const GLFWvidmode* mode = monitor ? glfwGetVideoMode(monitor) : nullptr;

    m_refreshRate = mode ? mode->refreshRate : 0;
}

void Window::setIcon(const uint8_t* rgba, int width, int height) {
    // GLFW copies the pixels and never writes through the pointer.
    GLFWimage image{width, height, const_cast<unsigned char*>(rgba)};
    glfwSetWindowIcon(m_handle, 1, &image);
}

void Window::setTitle(const std::string& title) {
    glfwSetWindowTitle(m_handle, title.c_str());
}

void Window::setMode(WindowMode windowMode) {
    if (!VKM_GUARD(windowMode != WindowMode::Count, "WindowMode::Count names no mode")) return;
    if (windowMode == m_mode || !place(windowMode)) return;
    LOG_INFO("Mode -> %s (refresh %dHz)", MODE_NAMES[static_cast<size_t>(windowMode)], m_refreshRate);
}

bool Window::place(WindowMode windowMode) {
    const std::optional<Placement> placed = placement(getCurrentMonitor(m_handle), windowMode);
    if (!placed) {
        if (firstRefusal("place")) {
            LOG_ERROR("Failed to get the video mode of the window's monitor; the window stays as it is");
        }
        return false;
    }

    if (placed->monitor) {
        glfwSetWindowMonitor(
            m_handle,
            placed->monitor,
            0,
            0,
            placed->width,
            placed->height,
            placed->refreshRate
        );
        setAmongOthers(m_handle, windowMode);
    } else {
        maximizeWithin(m_handle, *placed);
    }

    m_mode = windowMode;
    readMonitor();
    return true;
}

void Window::setVSync(bool enabled) {
    if (enabled == m_vsync) return;
    m_surface->setVSync(m_handle, enabled);
    m_vsync = enabled;
    LOG_INFO("VSync %s", enabled ? "ON" : "OFF");
}

void Window::setCursorMode(CursorMode mode) {
    if (mode == m_cursorMode) return;
    m_cursorMode = mode;
    applyCursor();
}

void Window::applyCursor() {
    auto glfwMode = GLFW_CURSOR_NORMAL;
    switch (m_cursorMode) {
        case CursorMode::Normal:
            glfwMode = GLFW_CURSOR_NORMAL;
            break;
        case CursorMode::Hidden:
            glfwMode = GLFW_CURSOR_HIDDEN;
            break;
        case CursorMode::Disabled:
            glfwMode = GLFW_CURSOR_DISABLED;
            break;
        case CursorMode::Captured:
            glfwMode = GLFW_CURSOR_CAPTURED;
            break;
    }
    glfwSetInputMode(m_handle, GLFW_CURSOR, glfwMode);

    // Entering and leaving Disabled moves the cursor, so the next poll takes no step from this.
    glfwGetCursorPos(m_handle, &m_cursorX, &m_cursorY);
    m_warped = true;
}

float Window::framebufferScale() const {
    // Minimized to nothing.
    if (m_windowWidth <= 0) return 1.0f;
    return static_cast<float>(m_width) / static_cast<float>(m_windowWidth);
}

} // namespace Vkm::Platform
