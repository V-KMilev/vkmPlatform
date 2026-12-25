// Tests the window on X11, on a server of the test's own that shows nothing.

#include <cstdlib>
#include <memory>
#include <string>

#include "vkm_platform/glfw_api.h"
#include "vkm_platform/process/child_process.h"
#include "vkm_platform/window/window.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"
#include "window_helpers.h"

// After all others, because they make macros of names such as None.
#include <X11/Xatom.h>
#include <X11/Xlib.h>

using Vkm::Platform::ChildProcess;
using Vkm::Platform::WindowMode;
using Vkm::PlatformTest::TestSurface;
using Vkm::Test::scratch;

namespace {

// Starts Xvfb and makes it this process's display.
void startServer(ChildProcess& server) {
    // It writes its display's number once a program can connect. -noreset keeps the root window's properties while none is connected.
    REQUIRE(server.start("/bin/sh", {"-c", "exec Xvfb -displayfd 3 -noreset 3> display"}, scratch()));
    const auto number = [] { return Vkm::Test::readText(scratch() / "display"); };
    WAIT_FOR(!server.running() || number().find('\n') != std::string::npos);
    if (!server.running()) Vkm::Test::skip("no virtual X server runs here: " + server.takeOutput());
    setenv("DISPLAY", (":" + number().substr(0, number().find('\n'))).c_str(), 1);
}

// Announces a window manager that tells a window's frame when it is asked. The root window stands for it and answers nothing.
void announceManager() {
    Display* display = XOpenDisplay(nullptr);
    REQUIRE(display != nullptr);
    const Window root = DefaultRootWindow(display);
    const auto atom   = [display](const char* name) { return XInternAtom(display, name, False); };
    const Atom does[] = {atom("_NET_FRAME_EXTENTS"), atom("_NET_REQUEST_FRAME_EXTENTS")};
    XChangeProperty(display, root, atom("_NET_SUPPORTING_WM_CHECK"), XA_WINDOW, 32, PropModeReplace, reinterpret_cast<const unsigned char*>(&root), 1);
    XChangeProperty(display, root, atom("_NET_SUPPORTED"), XA_ATOM, 32, PropModeReplace, reinterpret_cast<const unsigned char*>(does), 2);
    XCloseDisplay(display);
}

} // namespace

TEST("a window opens on X11 though the window manager never answers for its frame") {
    ChildProcess server;
    startServer(server);
    announceManager();
    glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_X11);
    const Vkm::Platform::Window window("x11", WindowMode::Windowed, std::make_unique<TestSurface>());
    CHECK(glfwGetWindowAttrib(window.glfwWindow(), GLFW_VISIBLE) == GLFW_TRUE);
}
