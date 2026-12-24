// Tests the window on GLFW's null platform, which needs no display.

#include <cstdint>
#include <cstdlib>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>

#include "vkm_log/assert.h"
#include "vkm_log/log_file.h"

#include "vkm_platform/glfw_api.h"
#include "vkm_platform/input/input_state.h"
#include "vkm_platform/window/window.h"
#include "vkm_platform/window/window_surface.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"

using Vkm::Platform::CursorMode;
using Vkm::Platform::InputState;
using Vkm::Platform::Key;
using Vkm::Platform::MouseButton;
using Vkm::Platform::Window;
using Vkm::Platform::WindowMode;
using Vkm::Platform::WindowSurface;

namespace {

enum class Behavior {
    Takes,
    Refuses,
    AsksTheImpossible
};

class TestSurface final : public WindowSurface {
    public:
        explicit TestSurface(Behavior behavior = Behavior::Takes) : m_behavior(behavior) {}
        ~TestSurface() override = default;

        TestSurface(const TestSurface& other) = delete;
        TestSurface& operator=(const TestSurface& other) = delete;

        TestSurface(TestSurface && other) = delete;
        TestSurface& operator=(TestSurface && other) = delete;

    public:
        std::string hint() const override {
            if (m_behavior != Behavior::AsksTheImpossible) {
                glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
                return "no graphics API";
            }
            // There is no OpenGL 3.9, so GLFW cannot make this window on any platform.
            glfwWindowHint(GLFW_CLIENT_API, GLFW_OPENGL_API);
            glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
            glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 9);
            return "OpenGL 3.9";
        }

        void attach(GLFWwindow*) override {
            if (m_behavior == Behavior::Refuses) throw std::runtime_error("this surface takes no window");
        }

        void present(GLFWwindow*) override { ++m_presents; }

        void setVSync(GLFWwindow*, bool) override { ++m_vsyncs; }

        int presents() const { return m_presents; }

        int vsyncs() const { return m_vsyncs; }

    private:
        Behavior m_behavior = Behavior::Takes;
        int      m_presents = 0;
        int      m_vsyncs   = 0;
};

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

TEST("a window presents through its surface and knows its monitor's refresh rate in each mode") {
    auto surface = std::make_unique<TestSurface>();
    const TestSurface& drawn = *surface;
    const std::unique_ptr<Window> window = openNull(WindowMode::Fullscreen, std::move(surface));
    CHECK(window->glfwWindow() != nullptr);
    CHECK(window->width() > 0);
    CHECK(window->height() > 0);
    CHECK(window->refreshRate() == 60);

    window->present();
    CHECK(drawn.presents() == 1);

    window->setMode(WindowMode::Windowed);
    CHECK(window->mode() == WindowMode::Windowed);
    CHECK(window->refreshRate() == 60);
    window->setMode(WindowMode::Fullscreen);
    CHECK(window->mode() == WindowMode::Fullscreen);
    CHECK(window->refreshRate() == 60);
}

TEST("a window opened Fullscreen takes the primary monitor, fills the work area when Windowed, and takes the monitor again when Fullscreen") {
    const std::unique_ptr<Window> window = openNull(WindowMode::Fullscreen);
    CHECK(window->mode() == WindowMode::Fullscreen);
    CHECK(glfwGetWindowMonitor(window->glfwWindow()) == glfwGetPrimaryMonitor());
    window->setMode(WindowMode::Windowed);
    CHECK(fillsWorkArea(*window));

    window->setMode(WindowMode::Fullscreen);
    CHECK(glfwGetWindowMonitor(window->glfwWindow()) == glfwGetPrimaryMonitor());
}

TEST("a fullscreen window whose monitor is disconnected takes another") {
    const std::unique_ptr<Window> window = openNull(WindowMode::Fullscreen);
    GLFWwindow* handle = window->glfwWindow();
    InputState input;

    // What GLFW does to a fullscreen window as its monitor is disconnected.
    const auto loseMonitor = [&] { glfwSetWindowMonitor(handle, nullptr, 0, 0, 640, 480, 0); };
    loseMonitor();
    window->poll(input);
    CHECK(glfwGetWindowMonitor(handle) == glfwGetPrimaryMonitor());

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

TEST("a window says whether it is minimized") {
    const std::unique_ptr<Window> window = openNull(WindowMode::Fullscreen);
    CHECK(!window->isMinimized());
    glfwIconifyWindow(window->glfwWindow());
    CHECK(window->isMinimized());
    glfwRestoreWindow(window->glfwWindow());
    CHECK(!window->isMinimized());
}

TEST("a window can open Windowed, and one that GLFW makes after it is still visible") {
    const std::unique_ptr<Window> window = openNull(WindowMode::Windowed);
    CHECK(window->mode() == WindowMode::Windowed);
    CHECK(glfwGetWindowAttrib(window->glfwWindow(), GLFW_VISIBLE) == GLFW_TRUE);
    CHECK(fillsWorkArea(*window));

    // A window that other code makes.
    GLFWwindow* panel = glfwCreateWindow(100, 100, "panel", nullptr, nullptr);
    REQUIRE(panel != nullptr);
    CHECK(glfwGetWindowAttrib(panel, GLFW_VISIBLE) == GLFW_TRUE);
    glfwDestroyWindow(panel);
}

TEST("setting the cursor mode that the window already has makes no GLFW call") {
    const std::unique_ptr<Window> window = openNull(WindowMode::Fullscreen);
    CHECK(window->cursorMode() == CursorMode::Normal);
    CHECK(glfwGetInputMode(window->glfwWindow(), GLFW_CURSOR) == GLFW_CURSOR_NORMAL);

    window->setCursorMode(CursorMode::Disabled);
    CHECK(window->cursorMode() == CursorMode::Disabled);
    CHECK(glfwGetInputMode(window->glfwWindow(), GLFW_CURSOR) == GLFW_CURSOR_DISABLED);

    // GLFW's own mode is changed behind the window's back, so a second request for the same mode would show.
    glfwSetInputMode(window->glfwWindow(), GLFW_CURSOR, GLFW_CURSOR_HIDDEN);
    window->setCursorMode(CursorMode::Disabled);
    CHECK(glfwGetInputMode(window->glfwWindow(), GLFW_CURSOR) == GLFW_CURSOR_HIDDEN);
}

TEST("a disabled cursor takes the mouse's own movement, without the desktop's acceleration") {
    const std::unique_ptr<Window> window = openNull(WindowMode::Fullscreen);
    window->setCursorMode(CursorMode::Disabled);
    CHECK(glfwGetInputMode(window->glfwWindow(), GLFW_RAW_MOUSE_MOTION) == GLFW_TRUE);
}

TEST("asking for the mode or the vsync that the window already has changes nothing") {
    auto surface             = std::make_unique<TestSurface>();
    const TestSurface& asked = *surface;
    const std::unique_ptr<Window> window = openNull(WindowMode::Fullscreen, std::move(surface));
    for (int frame = 0; frame < 3; ++frame) {
        window->setMode(WindowMode::Fullscreen);
        window->setVSync(false);
    }
    for (int frame = 0; frame < 3; ++frame) {
        window->setMode(WindowMode::Windowed);
        window->setVSync(true);
        // The window is moved behind the library's back, so placing it again for the same mode would show.
        if (frame == 0) glfwSetWindowPos(window->glfwWindow(), 40, 30);
    }
    int x, y;
    glfwGetWindowPos(window->glfwWindow(), &x, &y);
    CHECK(x == 40);
    CHECK(y == 30);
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

TEST("the pointer's movement counts in a poll but not in a pump") {
    const std::unique_ptr<Window> window = openNull(WindowMode::Fullscreen);
    GLFWwindow* handle = window->glfwWindow();
    const GLFWcursorposfun moved = windowsOwn(handle, glfwSetCursorPosCallback);
    InputState input;
    window->poll(input);
    input.endFrame();

    moved(handle, input.x() + 30.0, input.y() + 40.0);
    window->poll(input);
    CHECK(input.deltaX() == 30.0);
    CHECK(input.deltaY() == 40.0);
    input.endFrame();

    moved(handle, input.x() + 5.0, input.y());
    window->pump(input);
    window->poll(input);
    CHECK(input.deltaX() == 0.0);
}

TEST("the pointer's last position is kept when it leaves the window") {
    const std::unique_ptr<Window> window = openNull(WindowMode::Fullscreen);
    GLFWwindow* handle = window->glfwWindow();
    const GLFWcursorenterfun entered = windowsOwn(handle, glfwSetCursorEnterCallback);
    InputState input;

    glfwSetCursorPos(handle, 70.0, 80.0);
    entered(handle, GLFW_FALSE);
    window->poll(input);
    CHECK(input.x() == 70.0);
    CHECK(input.y() == 80.0);
}

TEST("the framebuffer's scale is its pixels over the window's size, and 1 while minimized") {
    const std::unique_ptr<Window> window = openNull(WindowMode::Fullscreen);
    GLFWwindow* handle = window->glfwWindow();
    const GLFWframebuffersizefun pixels = windowsOwn(handle, glfwSetFramebufferSizeCallback);
    const GLFWwindowsizefun sized = windowsOwn(handle, glfwSetWindowSizeCallback);

    pixels(handle, 2000, 1000);
    sized(handle, 1000, 500);
    CHECK(window->framebufferScale() == 2.0f);

    pixels(handle, 0, 0);
    sized(handle, 0, 0);
    CHECK(window->framebufferScale() == 1.0f);
}

TEST("a key or a button that changes between two polls is seen by the next one") {
    const std::unique_ptr<Window> window = openNull(WindowMode::Fullscreen);
    GLFWwindow* handle = window->glfwWindow();
    const GLFWkeyfun keyed = windowsOwn(handle, glfwSetKeyCallback);
    const GLFWmousebuttonfun clicked = windowsOwn(handle, glfwSetMouseButtonCallback);
    InputState input;

    keyed(handle, GLFW_KEY_W, 0, GLFW_PRESS, 0);
    clicked(handle, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS, 0);
    window->poll(input);
    CHECK(input.isKeyPressed(Key::W));
    CHECK(input.wasKeyStruck(Key::W));
    CHECK(input.isButtonPressed(MouseButton::Left));
    input.endFrame();

    // Let go while no poll runs. The next poll or pump hears it, so neither stays down.
    keyed(handle, GLFW_KEY_W, 0, GLFW_RELEASE, 0);
    clicked(handle, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE, 0);
    window->pump(input);
    CHECK(!input.isKeyPressed(Key::W));
    CHECK(!input.isButtonPressed(MouseButton::Left));
}

TEST("a surface that refuses its window leaves none open, and the next window opens") {
    CHECK(openFails(std::make_unique<TestSurface>(Behavior::Refuses)) == "this surface takes no window");
    CHECK(openNull(WindowMode::Fullscreen)->glfwWindow() != nullptr);
}

TEST("a window that GLFW cannot make throws with what the surface asked for") {
    const std::string thrown = openFails(std::make_unique<TestSurface>(Behavior::AsksTheImpossible));
    CHECK(thrown == "Failed to create window (requested OpenGL 3.9)");
    CHECK(openNull(WindowMode::Fullscreen)->glfwWindow() != nullptr);
}

TEST("a window refuses a missing surface, a mode that does not exist or a second window") {
    using Vkm::Test::Ended;
    const Ended surfaceless = Vkm::Test::inChild([] {
        if (openFails(nullptr) != "A window needs the surface a renderer draws through") std::exit(1);
    });
    const Ended counted = Vkm::Test::inChild([] {
        try {
            openNull(WindowMode::Count);
        } catch (const std::runtime_error& e) {
            if (std::string(e.what()) == "WindowMode::Count names no mode to open a window in") return;
        }
        std::exit(1);
    });
    const Ended second = Vkm::Test::inChild([] {
        const std::unique_ptr<Window> first = openNull(WindowMode::Fullscreen);
        const std::string refused = openFails(std::make_unique<TestSurface>());
        if (refused != "A window is already open: GLFW holds one at a time") std::exit(1);
        if (first->glfwWindow() == nullptr) std::exit(1);
    });
    const Ended expected = Vkm::Log::ASSERTS ? Ended::Stopped : Ended::Returned;
    CHECK(surfaceless == expected);
    CHECK(counted == expected);
    CHECK(second == expected);
}

TEST("setMode() refuses a mode that does not exist") {
    using Vkm::Test::Ended;
    const Ended ended = Vkm::Test::inChild([] {
        const std::unique_ptr<Window> window = openNull(WindowMode::Fullscreen);
        window->setMode(WindowMode::Count);
        if (window->mode() != WindowMode::Fullscreen) std::exit(1);
    });
    CHECK(ended == (Vkm::Log::ASSERTS ? Ended::Stopped : Ended::Returned));
    if (!Vkm::Log::ASSERTS) CHECK(Vkm::Test::countInLog("WindowMode::Count names no mode") == 1);
}

TEST("a line that the window logs has the library's name and the WINDOW category") {
    openNull(WindowMode::Fullscreen)->setVSync(true);

    std::istringstream log(Vkm::Test::logText());
    int lines = 0;
    for (std::string text; std::getline(log, text);) {
        const auto line = Vkm::Log::parseLine(text);
        REQUIRE(line.has_value());
        if (line->message.find("VSync ON") == std::string_view::npos) continue;
        ++lines;
        CHECK(line->suffix == "VKM-PLATFORM");
        CHECK(line->category == "WINDOW");
    }
    CHECK(lines == 1);
}

TEST("each different refusal by GLFW is logged once for a window") {
    const uint8_t pixel[4] = {255, 255, 255, 255};
    {
        const std::unique_ptr<Window> window = openNull(WindowMode::Fullscreen);
        window->setIcon(pixel, 0, 0);
        window->setIcon(pixel, 0, 0);
        // The same code as before with other words.
        glfwSetWindowSizeLimits(window->glfwWindow(), -5, -5, GLFW_DONT_CARE, GLFW_DONT_CARE);
    }
    // A window made again logs GLFW's refusals again.
    openNull(WindowMode::Fullscreen)->setIcon(pixel, 0, 0);

    std::istringstream log(Vkm::Test::logText());
    int refusals = 0;
    for (std::string text; std::getline(log, text);) {
        const auto line = Vkm::Log::parseLine(text);
        REQUIRE(line.has_value());
        if (line->message.find("GLFW refused") == std::string_view::npos) continue;
        ++refusals;
        CHECK(line->level == Vkm::Log::Level::Warning);
        CHECK(line->suffix == "VKM-PLATFORM");
    }
    CHECK(refusals == 3);
    CHECK(Vkm::Test::countInLog("Invalid window minimum size -5x-5") == 1);
}
