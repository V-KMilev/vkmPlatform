// Tests the window on GLFW's null platform, which needs no display.

#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

#include "vkm_log/assert.h"
#include "vkm_log/log_file.h"

#include "vkm_platform/glfw_api.h"
#include "vkm_platform/input/input_state.h"
#include "vkm_platform/window/window.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"
#include "window_helpers.h"

using Vkm::Platform::CursorMode;
using Vkm::Platform::InputState;
using Vkm::Platform::Key;
using Vkm::Platform::MouseButton;
using Vkm::Platform::Window;
using Vkm::Platform::WindowMode;
using Vkm::PlatformTest::Behavior;
using Vkm::PlatformTest::TestSurface;

namespace {

std::unique_ptr<Window> openNull(
    WindowMode mode,
    std::unique_ptr<TestSurface> surface = std::make_unique<TestSurface>()
) {
    // GLFW's null platform has one 1920x1080 monitor at 60 Hz.
    glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_NULL);
    return std::make_unique<Window>("null", mode, std::move(surface));
}

std::string openFails(std::unique_ptr<TestSurface> surface) {
    try {
        openNull(WindowMode::Fullscreen, std::move(surface));
    } catch (const std::runtime_error& e) {
        return e.what();
    }
    return {};
}

bool fillsWorkArea(const Window& window) {
    GLFWwindow* handle = window.glfwWindow();
    int areaX, areaY, areaWidth, areaHeight;
    glfwGetMonitorWorkarea(glfwGetPrimaryMonitor(), &areaX, &areaY, &areaWidth, &areaHeight);
    int left, top, right, bottom;
    glfwGetWindowFrameSize(handle, &left, &top, &right, &bottom);
    int x, y;
    glfwGetWindowPos(handle, &x, &y);
    return glfwGetWindowMonitor(handle) == nullptr
        && glfwGetWindowAttrib(handle, GLFW_MAXIMIZED) == GLFW_TRUE
        && x - left == areaX
        && y - top == areaY
        && left + window.width() + right == areaWidth
        && top + window.height() + bottom == areaHeight;
}

template<typename Callback>
Callback windowsOwn(GLFWwindow* window, Callback (*set)(GLFWwindow*, Callback)) {
    // GLFW returns the callback it held when another is set, so this one is put back at once.
    const Callback own = set(window, nullptr);
    set(window, own);
    return own;
}

} // namespace

TEST("a window fills its monitor when Fullscreen or Borderless and the work area when Windowed, whichever it opened in") {
    for (const WindowMode opened : {WindowMode::Fullscreen, WindowMode::Borderless, WindowMode::Windowed}) {
        auto surface = std::make_unique<TestSurface>();
        const TestSurface& drawn = *surface;
        const std::unique_ptr<Window> window = openNull(opened, std::move(surface));
        GLFWwindow* handle = window->glfwWindow();
        CHECK(glfwGetWindowAttrib(handle, GLFW_VISIBLE) == GLFW_TRUE);
        CHECK(window->width() > 0);
        CHECK(window->height() > 0);
        window->present();
        CHECK(drawn.presents() == 1);

        for (const WindowMode mode : {opened, WindowMode::Windowed, WindowMode::Borderless, WindowMode::Fullscreen, opened}) {
            window->setMode(mode);
            CHECK(window->mode() == mode);
            CHECK(window->refreshRate() == 60);
            if (mode == WindowMode::Windowed) CHECK(fillsWorkArea(*window));
            else                              CHECK(glfwGetWindowMonitor(handle) == glfwGetPrimaryMonitor());
        }

        // A window that other code makes.
        GLFWwindow* panel = glfwCreateWindow(100, 100, "panel", nullptr, nullptr);
        REQUIRE(panel != nullptr);
        CHECK(glfwGetWindowAttrib(panel, GLFW_VISIBLE) == GLFW_TRUE);
        glfwDestroyWindow(panel);
    }
}

TEST("a window that fills its monitor takes another when that one is disconnected") {
    const std::unique_ptr<Window> window = openNull(WindowMode::Borderless);
    GLFWwindow* handle = window->glfwWindow();
    InputState input;

    // What GLFW does to such a window as its monitor is disconnected.
    const auto loseMonitor = [&] { glfwSetWindowMonitor(handle, nullptr, 0, 0, 640, 480, 0); };
    loseMonitor();
    window->poll(input);
    CHECK(glfwGetWindowMonitor(handle) == glfwGetPrimaryMonitor());
    CHECK(window->mode() == WindowMode::Borderless);

    // A minimized one waits until it is restored.
    glfwIconifyWindow(handle);
    loseMonitor();
    window->poll(input);
    CHECK(glfwGetWindowMonitor(handle) == nullptr);
    glfwRestoreWindow(handle);
    window->poll(input);
    CHECK(glfwGetWindowMonitor(handle) == glfwGetPrimaryMonitor());

    // A windowed one has none to lose.
    window->setMode(WindowMode::Windowed);
    window->poll(input);
    CHECK(fillsWorkArea(*window));
}

TEST("a window knows when another one takes the focus, and a borderless one then stays on its monitor while a fullscreen one is minimized") {
    for (const WindowMode opened : {WindowMode::Fullscreen, WindowMode::Borderless, WindowMode::Windowed}) {
        const std::unique_ptr<Window> window = openNull(opened);
        GLFWwindow* handle = window->glfwWindow();
        for (const WindowMode mode : {opened, WindowMode::Borderless, WindowMode::Fullscreen}) {
            window->setMode(mode);
            glfwRestoreWindow(handle);
            glfwFocusWindow(handle);
            REQUIRE(glfwGetWindowAttrib(handle, GLFW_FOCUSED) == GLFW_TRUE);
            CHECK(window->isFocused());
            GLFWwindow* other = glfwCreateWindow(100, 100, "other", nullptr, nullptr);
            REQUIRE(other != nullptr);
            CHECK(glfwGetWindowAttrib(handle, GLFW_FOCUSED) == GLFW_FALSE);
            CHECK(!window->isFocused());
            CHECK(window->isMinimized() == (mode == WindowMode::Fullscreen));
            if (mode != WindowMode::Windowed) CHECK(glfwGetWindowMonitor(handle) == glfwGetPrimaryMonitor());
            glfwDestroyWindow(other);
        }
    }
}

TEST("on Windows other windows can lie over a borderless window and none over a fullscreen one, and each fits its monitor again as its focus comes back") {
#if defined(_WIN32)
    glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_WIN32);
    const bool shows = glfwInit() && glfwGetPrimaryMonitor();
    glfwTerminate();
    if (!shows) Vkm::Test::skip("no desktop to open a window on");

    for (const WindowMode opened : {WindowMode::Fullscreen, WindowMode::Borderless}) {
        const auto window = std::make_unique<Window>("win32", opened, std::make_unique<TestSurface>());
        GLFWwindow* handle = window->glfwWindow();
        const HWND native = glfwGetWin32Window(handle);
        const auto coversOthers = [native] { return (GetWindowLongW(native, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0; };
        CHECK(coversOthers() == (opened == WindowMode::Fullscreen));

        for (const WindowMode mode : {WindowMode::Windowed, WindowMode::Fullscreen, WindowMode::Borderless, WindowMode::Fullscreen, opened}) {
            window->setMode(mode);
            CHECK(coversOthers() == (mode == WindowMode::Fullscreen));
        }

        // The size it had under the desktop's last resolution.
        SetWindowPos(native, nullptr, 0, 0, 640, 400, SWP_NOZORDER | SWP_NOACTIVATE);
        windowsOwn(handle, glfwSetWindowFocusCallback)(handle, GLFW_TRUE);
        InputState input;
        window->poll(input);
        int width, height;
        glfwGetWindowSize(handle, &width, &height);
        const GLFWvidmode* shown = glfwGetVideoMode(glfwGetPrimaryMonitor());
        CHECK(width == shown->width);
        CHECK(height == shown->height);
        CHECK(coversOthers() == (opened == WindowMode::Fullscreen));
    }
#else
    Vkm::Test::skip("only Windows lays a window over all others, and leaves its size alone");
#endif
}

TEST("a disabled cursor takes the mouse's own movement, without the desktop's acceleration") {
    const std::unique_ptr<Window> window = openNull(WindowMode::Fullscreen);
    window->setCursorMode(CursorMode::Disabled);
    CHECK(glfwGetInputMode(window->glfwWindow(), GLFW_RAW_MOUSE_MOTION) == GLFW_TRUE);
}

TEST("asking for the mode, the vsync or the cursor that the window already has changes nothing") {
    auto surface = std::make_unique<TestSurface>();
    const TestSurface& asked = *surface;
    const std::unique_ptr<Window> window = openNull(WindowMode::Fullscreen, std::move(surface));
    GLFWwindow* handle = window->glfwWindow();
    for (int frame = 0; frame < 3; ++frame) {
        window->setMode(WindowMode::Fullscreen);
        window->setVSync(false);
        window->setCursorMode(CursorMode::Normal);
    }
    CHECK(glfwGetInputMode(handle, GLFW_CURSOR) == GLFW_CURSOR_NORMAL);

    for (int frame = 0; frame < 3; ++frame) {
        window->setMode(WindowMode::Windowed);
        window->setVSync(true);
        window->setCursorMode(CursorMode::Disabled);
        if (frame > 0) continue;
        CHECK(glfwGetInputMode(handle, GLFW_CURSOR) == GLFW_CURSOR_DISABLED);
        // GLFW's window and cursor are changed behind the library's back, so setting either again would show.
        glfwSetWindowPos(handle, 40, 30);
        glfwSetInputMode(handle, GLFW_CURSOR, GLFW_CURSOR_HIDDEN);
    }
    int x, y;
    glfwGetWindowPos(handle, &x, &y);
    CHECK(x == 40);
    CHECK(y == 30);
    CHECK(window->cursorMode() == CursorMode::Disabled);
    CHECK(glfwGetInputMode(handle, GLFW_CURSOR) == GLFW_CURSOR_HIDDEN);
    CHECK(asked.vsyncs() == 1);
    CHECK(Vkm::Test::countInLog("Mode -> Fullscreen") == 0);
    CHECK(Vkm::Test::countInLog("VSync OFF") == 0);
    CHECK(Vkm::Test::countInLog("Mode -> Windowed") == 1);
    CHECK(Vkm::Test::countInLog("VSync ON") == 1);
}

TEST("the close button is reported by the next poll and does not close the window") {
    const std::unique_ptr<Window> window = openNull(WindowMode::Fullscreen);
    const GLFWwindowclosefun close = windowsOwn(window->glfwWindow(), glfwSetWindowCloseCallback);
    REQUIRE(close != nullptr);
    InputState input;

    close(window->glfwWindow());
    CHECK(!window->closeClicked());
    window->poll(input);
    CHECK(window->closeClicked());
    window->poll(input);
    CHECK(!window->closeClicked());

    // Pressed while the program pumps through its startup; the first poll afterwards reports it.
    window->pump(input);
    close(window->glfwWindow());
    window->pump(input);
    window->poll(input);
    CHECK(window->closeClicked());
    CHECK(window->glfwWindow() != nullptr);
}

TEST("the framebuffer's scale is its pixels over the window's size, and 1 while minimized") {
    const std::unique_ptr<Window> window = openNull(WindowMode::Fullscreen);
    GLFWwindow* handle = window->glfwWindow();
    const GLFWframebuffersizefun pixels = windowsOwn(handle, glfwSetFramebufferSizeCallback);
    const GLFWwindowsizefun sized = windowsOwn(handle, glfwSetWindowSizeCallback);

    pixels(handle, 2000, 1000);
    sized(handle, 1000, 500);
    CHECK(!window->isMinimized());
    CHECK(window->framebufferScale() == 2.0f);

    glfwIconifyWindow(handle);
    pixels(handle, 0, 0);
    sized(handle, 0, 0);
    CHECK(window->isMinimized());
    CHECK(window->framebufferScale() == 1.0f);

    glfwRestoreWindow(handle);
    CHECK(!window->isMinimized());
}

TEST("the log names the size that the window has once the desktop has placed it, and each later one, once") {
    const std::unique_ptr<Window> window = openNull(WindowMode::Fullscreen);
    GLFWwindow* handle = window->glfwWindow();
    const GLFWframebuffersizefun pixels = windowsOwn(handle, glfwSetFramebufferSizeCallback);
    InputState input;
    const auto pollAt = [&](int width, int height) {
        pixels(handle, width, height);
        for (int frame = 0; frame < 3; ++frame) window->poll(input);
    };

    pollAt(1600, 900);
    CHECK(Vkm::Test::countInLog("1920x1080") == 0);
    CHECK(Vkm::Test::countInLog("Size -> 1600x900") == 1);

    pollAt(800, 600);
    CHECK(Vkm::Test::countInLog("Size -> 800x600") == 1);

    // Windows makes a minimized window nothing large, and gives it its size back.
    glfwIconifyWindow(handle);
    pollAt(0, 0);
    glfwRestoreWindow(handle);
    pollAt(800, 600);
    CHECK(Vkm::Test::countInLog("Size -> ") == 2);
}

TEST("what a person does between two polls is seen by the next one") {
    const std::unique_ptr<Window> window = openNull(WindowMode::Fullscreen);
    GLFWwindow* handle = window->glfwWindow();
    const GLFWkeyfun keyed = windowsOwn(handle, glfwSetKeyCallback);
    const GLFWmousebuttonfun clicked = windowsOwn(handle, glfwSetMouseButtonCallback);
    const GLFWcursorposfun moved = windowsOwn(handle, glfwSetCursorPosCallback);
    const GLFWcursorenterfun entered = windowsOwn(handle, glfwSetCursorEnterCallback);
    InputState input;
    window->poll(input);
    input.endFrame();

    keyed(handle, GLFW_KEY_W, 0, GLFW_PRESS, 0);
    clicked(handle, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS, 0);
    moved(handle, input.x() + 30.0, input.y() + 40.0);
    window->poll(input);
    CHECK(input.isKeyPressed(Key::W));
    CHECK(input.wasKeyStruck(Key::W));
    CHECK(input.isButtonPressed(MouseButton::Left));
    CHECK(input.deltaX() == 30.0);
    CHECK(input.deltaY() == 40.0);
    input.endFrame();

    // A pump hears what is let go, so neither stays down. Movement during a pump is no frame's step.
    keyed(handle, GLFW_KEY_W, 0, GLFW_RELEASE, 0);
    clicked(handle, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
    moved(handle, input.x() + 5.0, input.y());
    window->pump(input);
    CHECK(!input.isKeyPressed(Key::W));
    CHECK(!input.isButtonPressed(MouseButton::Left));
    window->poll(input);
    CHECK(input.deltaX() == 0.0);

    // The pointer leaves the window, and its last position is kept.
    glfwSetCursorPos(handle, 70.0, 80.0);
    entered(handle, GLFW_FALSE);
    window->poll(input);
    CHECK(input.x() == 70.0);
    CHECK(input.y() == 80.0);
}

TEST("a window that cannot be made says why, and the next one opens") {
    const std::pair<Behavior, const char*> rows[] = {
        {Behavior::Refuses, "this surface takes no window"},
        {Behavior::AsksTheImpossible, "Failed to create window (requested OpenGL 3.9)"},
    };
    for (const auto& [behavior, why] : rows) {
        CHECK(openFails(std::make_unique<TestSurface>(behavior)) == why);
        CHECK(openNull(WindowMode::Fullscreen)->glfwWindow() != nullptr);
    }
}
