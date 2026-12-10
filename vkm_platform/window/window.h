#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "vkm_platform/input/key.h"
#include "vkm_platform/window/window_surface.h"

struct GLFWwindow;

namespace Vkm::Platform {

class InputState;

/// How the window takes its monitor; neither has a size of its own.
enum class WindowMode {
    Fullscreen,  ///< The whole monitor, in the video mode it shows, so the display changes no mode.
    Windowed,    ///< A window over the monitor's work area, maximized, so its frame stays on the screen.
    Count
};

/// Whether the cursor shows, and whether it may leave the window.
enum class CursorMode {
    Normal,    ///< Visible, free to leave the window.
    Hidden,    ///< Invisible, unrestricted.
    Disabled,  ///< Hidden and confined, as a first-person camera wants.
    Captured   ///< Visible but confined.
};

/**
 * @brief The program's window, open while the object lives: the WindowSurface a renderer draws into it through, its place on its monitor, and its events, polled into the caller's InputState.
 *
 * One at a time, made, polled and asked on the main thread, as GLFW requires. It reports its close button; ending the program is its caller's.
 */
class Window {
    public:
        /**
         * @brief Open the window on the primary monitor in @p mode, titled @p title.
         *
         * @param surface What the renderer draws into it through: hinted before the window exists, given it after, and kept to present each frame.
         * @throws std::runtime_error when the primary monitor shows no video mode, or GLFW or the surface fails; nothing is left open. No surface, a second Window while one is open, or @p mode Count, is a caller's error.
         */
        Window(const std::string& title, WindowMode mode, std::unique_ptr<WindowSurface> surface);
        ~Window();

        Window(const Window& other) = delete;
        Window& operator=(const Window& other) = delete;

        Window(Window && other) = delete;
        Window& operator=(Window && other) = delete;

    public:
        /// Take the window's events into @p input, the frame's state, the pointer's step measured once; closeClicked() then says whether they held the close button.
        void poll(InputState& input);

        /// Take the window's events into @p input with no frame, as a long startup must so the desktop does not mark the window hung: the pointer's movement there is no frame's step.
        void pump(InputState& input);

        /// Show the frame drawn, through the window's surface.
        void present();

        /**
         * @brief Set the window's and the taskbar's icon.
         *
         * @param rgba   8-bit RGBA pixels, @p width by @p height, the top row first; copied.
         * @param width  Its width in pixels.
         * @param height Its height in pixels.
         */
        void setIcon(const uint8_t* rgba, int width, int height);

        /// Name the window @p title, in its title bar and wherever the system lists windows.
        void setTitle(const std::string& title);

        /**
         * @brief Put the window on the monitor it is on as @p windowMode has it.
         *
         * The mode it is in already changes nothing, and so does a monitor showing no video mode, said once. Count is a caller's error.
         */
        void setMode(WindowMode windowMode);

        /// Wait for the display's refresh before presenting, or not; off as the window opens, and what it is already changes nothing.
        void setVSync(bool enabled);

        /// Show the cursor as @p mode has it; Normal as the window opens, and the mode it shows already changes nothing.
        void setCursorMode(CursorMode mode);

        /**
         * @brief Framebuffer pixels per screen coordinate, in which GLFW gives the window's geometry and the cursor: anything crossing to the drawable multiplies by it.
         *
         * @return 1 with no scaling, and while the window is minimized to nothing.
         */
        float framebufferScale() const;

        /// Whether the window's close button was pressed in the events the last poll() took, or a pump() since the one before: a report for the caller to act on, the window staying open.
        bool closeClicked() const { return m_closeClicked; }

        /// The refresh rate in Hz of the monitor the window is on, as it was when the window was made, moved or changed mode; 0 where the monitor names none.
        int refreshRate() const { return m_refreshRate; }

        /// The mode the window is in: the one it opened in, or the last setMode() put it in.
        WindowMode mode() const { return m_mode; }

        /// Whether setVSync() last turned vsync on.
        bool vsync() const { return m_vsync; }

        /// The cursor mode last set.
        CursorMode cursorMode() const { return m_cursorMode; }

        /// The framebuffer's width in pixels, which differs from the window's on a HiDPI display.
        int width() const { return m_width; }

        /// The framebuffer's height in pixels, as width() is.
        int height() const { return m_height; }

        /// The GLFW window, for code that links glfw itself.
        GLFWwindow* glfwWindow() const { return m_handle; }

    private:
        /// Make the window and give it to @p surface, after glfwInit: the constructor's part that GLFW's end undoes when it throws.
        void open(const std::string& title, std::unique_ptr<WindowSurface> surface);

        /// Give GLFW the cursor mode, and take where that put the pointer as no step of the user's.
        void applyCursor();

        /// Read refreshRate() off the monitor the window is on now, so no call of it asks the display.
        void readMonitor();

        /// Give @p input the keys and buttons that went up or down since the last poll or pump, then GLFW's events, its callbacks holding it while they run.
        void pollInto(InputState& input);

    private:
        GLFWwindow*                    m_handle = nullptr;
        std::unique_ptr<WindowSurface> m_surface;           ///< Given the window once it is made, and let go before it is destroyed.
        InputState*                    m_input  = nullptr;  ///< The state a poll() or pump() fills, while it runs; null between them.

        std::vector<std::pair<Key, bool>>         m_keysBetween;     ///< Keys GLFW said went down (true) or up between polls, as a window losing the focus lets every one go: the next poll takes them, so none stays down.
        std::vector<std::pair<MouseButton, bool>> m_buttonsBetween;  ///< Buttons, as m_keysBetween keeps keys.

        bool m_closeHeard   = false;  ///< The close button, pressed since the last poll() took it.
        bool m_closeClicked = false;  ///< What the last poll() took of m_closeHeard.

        int m_width  = 0;  ///< Framebuffer pixels.
        int m_height = 0;

        int        m_windowWidth = 0;      ///< Screen coordinates, kept by callback.
        double     m_cursorX     = 0.0;    ///< Screen coordinates, kept by callback.
        double     m_cursorY     = 0.0;
        bool       m_warped      = false;  ///< The window moved the pointer since the last poll(), which takes that as no step.
        CursorMode m_cursorMode  = CursorMode::Normal;

        WindowMode m_mode        = WindowMode::Fullscreen;
        bool       m_vsync       = false;
        int        m_refreshRate = 0;  ///< The monitor's, as readMonitor() last read it.
};

} // namespace Vkm::Platform
