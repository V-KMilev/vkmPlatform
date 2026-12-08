#define VKM_LOG_CATEGORY "WINDOW"

#include "vkm_platform/window/window.h"

#include <algorithm>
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

bool g_open = false;  ///< Whether a Window is open: GLFW is the process's, so two at once would share it and the first's end would close both. Main thread only.

std::mutex            g_refusalsMutex;
std::set<std::string> g_refusals;  ///< Each refusal said: GLFW's by its code and text, the window's own by name; under g_refusalsMutex.

bool firstRefusal(const std::string& refusal) {
    // Said once: one a caller asks again each frame would fill the log.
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
        // A display unplugged since the last poll still has a handle, but its mode is null.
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
    GLFWmonitor* monitor     = nullptr;  ///< The monitor a fullscreen window takes; null for a window, which is maximized with its frame inside the rectangle.
    int          x           = 0;        ///< A window's, in screen coordinates; a fullscreen window is at its monitor's.
    int          y           = 0;
    int          width       = 0;
    int          height      = 0;
    int          refreshRate = 0;        ///< A fullscreen window's, in Hz; 0 for a window.
};

std::optional<Placement> placement(GLFWmonitor* monitor, WindowMode mode) {
    const GLFWvidmode* shown = monitor ? glfwGetVideoMode(monitor) : nullptr;
    if (!shown) return std::nullopt;

    Placement placed;
    if (mode == WindowMode::Fullscreen) {
        placed.monitor     = monitor;
        placed.width       = shown->width;
        placed.height      = shown->height;
        placed.refreshRate = shown->refreshRate;
    } else {
        glfwGetMonitorWorkarea(monitor, &placed.x, &placed.y, &placed.width, &placed.height);
    }
    return placed;
}

void maximizeWithin(GLFWwindow* window, const Placement& area) {
    // A window filling the area, then maximized: docs/how-it-works.md says why both. Out of fullscreen first, so the frame read is a window's.
    glfwSetWindowMonitor(window, nullptr, area.x, area.y, area.width, area.height, 0);
    int left, top, right, bottom;
    glfwGetWindowFrameSize(window, &left, &top, &right, &bottom);

    const int contentX      = area.x + left;
    const int contentY      = area.y + top;
    const int contentWidth  = area.width - left - right;
    const int contentHeight = area.height - top - bottom;
    glfwSetWindowMonitor(window, nullptr, contentX, contentY, contentWidth, contentHeight, 0);
    glfwMaximizeWindow(window);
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

    // Each window hears GLFW's refusals afresh, so a second attempt's failure is said too.
    {
        std::lock_guard<std::mutex> lock(g_refusalsMutex);
        g_refusals.clear();
    }
    // What GLFW refuses it otherwise keeps to itself.
    glfwSetErrorCallback(logGlfwError);
    if (!glfwInit()) throw std::runtime_error("Failed to initialize GLFW");

    try {
        open(title, std::move(surface));
    } catch (...) {
        // Destroys a window made too, which its surface has let go by now.
        glfwTerminate();
        throw;
    }
    g_open = true;
    LOG_INFO("Opened the window '%s' (%dx%d, refresh %dHz)", title.c_str(), m_width, m_height, m_refreshRate);
}

Window::~Window() {
    // The surface first: what it holds of the window goes before the window.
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

    // Hidden until placed, and a fullscreen one at the rate its monitor shows; both put back, as GLFW keeps a hint for every later window, ImGui's detached panels too.
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    glfwWindowHint(GLFW_REFRESH_RATE, placed->refreshRate);
    m_handle = glfwCreateWindow(placed->width, placed->height, title.c_str(), placed->monitor, nullptr);
    glfwWindowHint(GLFW_VISIBLE, GLFW_TRUE);
    glfwWindowHint(GLFW_REFRESH_RATE, GLFW_DONT_CARE);

    // Usually a surface the driver cannot give; GLFW's line above says what.
    if (!m_handle) throw std::runtime_error("Failed to create window (requested " + requested + ")");

    // A surface that throws is let go as the throw leaves here, before the constructor's glfwTerminate destroys the window.
    surface->attach(m_handle);
    m_surface = std::move(surface);

    glfwGetFramebufferSize(m_handle, &m_width, &m_height);

    // Set before any callback that reads it is registered.
    glfwSetWindowUserPointer(m_handle, this);

    // Framebuffer, not window, size: this also catches DPI changes.
    glfwSetFramebufferSizeCallback(m_handle, [](GLFWwindow* w, int width, int height) {
        Window& window = owner(w);
        window.m_width  = width;
        window.m_height = height;
    });

    // Kept by callback, not asked per frame: on X11 each question is a server round trip.
    glfwGetWindowSize(m_handle, &m_windowWidth, nullptr);
    glfwSetWindowSizeCallback(m_handle, [](GLFWwindow* w, int width, int) {
        owner(w).m_windowWidth = width;
    });

    glfwSetWindowCloseCallback(m_handle, [](GLFWwindow* w) { owner(w).m_closeHeard = true; });

    // A code no key has (GLFW_KEY_UNKNOWN) is dropped here.
    glfwSetKeyCallback(m_handle, [](GLFWwindow* w, int code, int, int action, int) {
        Window& window = owner(w);
        const std::optional<Key> key = keyFromGlfw(code);
        const bool down = action == GLFW_PRESS || action == GLFW_REPEAT;
        if (!key) return;
        if (window.m_input) window.m_input->setKey(*key, down);
        else                window.m_keysBetween.emplace_back(*key, down);
    });

    // Characters with layout and modifiers applied, for text fields.
    glfwSetCharCallback(m_handle, [](GLFWwindow* w, unsigned int codepoint) {
        if (InputState* input = owner(w).m_input) input->addText(static_cast<char32_t>(codepoint));
    });

    // An event, not a poll, so a click pressed and released within one poll is still seen.
    glfwSetMouseButtonCallback(m_handle, [](GLFWwindow* w, int code, int action, int) {
        Window& window = owner(w);
        const std::optional<MouseButton> button = mouseButtonFromGlfw(code);
        const bool down = action == GLFW_PRESS;
        if (!button) return;
        if (window.m_input) window.m_input->setButton(*button, down);
        else                window.m_buttonsBetween.emplace_back(*button, down);
    });

    // The wheel's vertical turn alone: InputState keeps no horizontal scroll.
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

    // Leaving reports no position; the last one reported is still inside the window.
    glfwSetCursorEnterCallback(m_handle, [](GLFWwindow* w, int entered) {
        Window& window = owner(w);
        if (!entered) glfwGetCursorPos(w, &window.m_cursorX, &window.m_cursorY);
    });

    // Moved, it may lie on another monitor.
    glfwSetWindowPosCallback(m_handle, [](GLFWwindow* w, int, int) { owner(w).readMonitor(); });

    // A fullscreen window is shown as it is made; a window once its frame is placed.
    if (!placed->monitor) {
        maximizeWithin(m_handle, *placed);
        glfwShowWindow(m_handle);
    }

    // Also seeds the first poll's pointer, with no step.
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
    // The next poll measures from here.
    input.warpTo(m_cursorX, m_cursorY);
    m_warped = false;
}

void Window::pollInto(InputState& input) {
    for (const auto& [key, down] : m_keysBetween) input.setKey(key, down);
    for (const auto& [button, down] : m_buttonsBetween) input.setButton(button, down);
    m_keysBetween.clear();
    m_buttonsBetween.clear();

    m_input = &input;
    glfwPollEvents();
    m_input = nullptr;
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
    // GLFW copies the pixels, and reads them through a non-const pointer it never writes.
    GLFWimage image{width, height, const_cast<unsigned char*>(rgba)};
    glfwSetWindowIcon(m_handle, 1, &image);
}

void Window::setTitle(const std::string& title) {
    glfwSetWindowTitle(m_handle, title.c_str());
}

void Window::setMode(WindowMode windowMode) {
    if (!VKM_GUARD(windowMode != WindowMode::Count, "WindowMode::Count names no mode")) return;
    if (windowMode == m_mode) return;

    const std::optional<Placement> placed = placement(getCurrentMonitor(m_handle), windowMode);
    if (!placed) {
        if (firstRefusal("setMode")) {
            LOG_ERROR("Failed to get the video mode of the window's monitor; the window stays as it is");
        }
        return;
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
    } else {
        maximizeWithin(m_handle, *placed);
    }

    m_mode = windowMode;
    readMonitor();

    const char* named = windowMode == WindowMode::Fullscreen ? "Fullscreen" : "Windowed";
    LOG_INFO("Mode -> %s (%dx%d @ %dHz)", named, placed->width, placed->height, m_refreshRate);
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

    // Entering and leaving Disabled warps the cursor, which is no movement of the user's.
    glfwGetCursorPos(m_handle, &m_cursorX, &m_cursorY);
    m_warped = true;
}

float Window::framebufferScale() const {
    // A window minimized to nothing has no scale of its own.
    if (m_windowWidth <= 0) return 1.0f;
    return static_cast<float>(m_width) / static_cast<float>(m_windowWidth);
}

} // namespace Vkm::Platform
