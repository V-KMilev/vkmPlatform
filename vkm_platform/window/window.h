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

/**
 * @brief How the window fills its monitor.
 *
 * No mode has a size to choose.
 */
enum class WindowMode {
    Fullscreen,  ///< Fills the monitor without a frame, in the video mode it already shows, and is minimized when another window takes the focus. On Windows no other window lies over it. It takes another monitor when its own is disconnected.
    Borderless,  ///< Fills the monitor as Fullscreen does, but stays there while another window has the focus, and that one can lie over it.
    Windowed,    ///< Fills the monitor's work area, maximized.
    Count
};

/// Whether the cursor shows, and whether it may leave the window.
enum class CursorMode {
    Normal,    ///< Visible, and free to leave the window.
    Hidden,    ///< Invisible, and free to leave the window.
    Disabled,  ///< Invisible, and kept in the window. The pointer moves as the mouse does, without the desktop's speed and acceleration, where the system tells that.
    Captured   ///< Visible, and kept in the window.
};

/**
 * @brief The program's window, which is open for as long as the object lives.
 *
 * Only one can be open at a time. GLFW requires that it is made, polled and asked on the main thread. The close button is only reported: the caller decides whether to end the program.
 */
class Window {
    public:
        /**
         * @brief Open the window on the primary monitor in @p mode, titled @p title.
         *
         * @param surface What the renderer draws through. The constructor asks it for hints, makes the window, and then gives it the window.
         * @throws std::runtime_error when the primary monitor shows no video mode, or when GLFW or the surface fails; nothing is left open. A missing surface, a second Window while one is open and the mode Count are the caller's errors.
         */
        Window(const std::string& title, WindowMode mode, std::unique_ptr<WindowSurface> surface);
        ~Window();

        Window(const Window& other) = delete;
        Window& operator=(const Window& other) = delete;

        Window(Window && other) = delete;
        Window& operator=(Window && other) = delete;

    public:
        /**
         * @brief Take the window's events into @p input, the state of this frame.
         *
         * The pointer's step is measured over the whole poll.
         */
        void poll(InputState& input);

        /**
         * @brief Take the window's events into @p input outside a frame, as a long startup does so that the desktop does not mark the window as hung.
         *
         * Pointer movement seen here counts as no frame's step.
         */
        void pump(InputState& input);

        /// Show the frame that was drawn, through the window's surface.
        void present();

        /**
         * @brief Set the icon of the window and of its taskbar entry.
         *
         * @param rgba   8-bit RGBA pixels, @p width by @p height, top row first. They are copied.
         * @param width  In pixels.
         * @param height In pixels.
         */
        void setIcon(const uint8_t* rgba, int width, int height);

        /// Set the title shown in the title bar.
        void setTitle(const std::string& title);

        /**
         * @brief Put the window in @p windowMode, on the monitor it is on.
         *
         * Asking for the current mode changes nothing. Neither does asking while the monitor shows no video mode, which is logged once. Count is the caller's error.
         */
        void setMode(WindowMode windowMode);

        /**
         * @brief Set whether present() waits for the display's refresh.
         *
         * Off when the window opens; setting the current value changes nothing.
         */
        void setVSync(bool enabled);

        /**
         * @brief Show the cursor as @p mode says.
         *
         * Normal when the window opens; setting the current mode changes nothing.
         */
        void setCursorMode(CursorMode mode);

        /**
         * @brief How many framebuffer pixels one screen coordinate covers.
         *
         * GLFW gives the window's geometry and the cursor in screen coordinates.
         *
         * @return 1 where the display does not scale, and while the window is minimized to nothing.
         */
        float framebufferScale() const;

        /**
         * @brief Whether the close button was pressed in the events the last poll() took.
         *
         * A press during a pump() is reported by the next poll(). The window stays open.
         */
        bool closeClicked() const { return m_closeClicked; }

        /**
         * @brief Whether the window is minimized, as the events so far say.
         *
         * present() may then return at once even with vsync on, so a loop that only the display paces must wait by other means. On Wayland this is always false, because a program is not told.
         */
        bool isMinimized() const { return m_minimized; }

        /// Whether the window has the keyboard's focus, as the events so far say.
        bool isFocused() const { return m_focused; }

        /**
         * @brief The refresh rate in Hz of the monitor the window is on, or 0 where the monitor names none.
         *
         * Read when the window is made, moved, changes mode or, filling its monitor, has the focus back.
         */
        int refreshRate() const { return m_refreshRate; }

        /// The mode the window is in.
        WindowMode mode() const { return m_mode; }

        /// Whether vsync is on.
        bool vsync() const { return m_vsync; }

        /// The cursor mode set last.
        CursorMode cursorMode() const { return m_cursorMode; }

        /// The framebuffer's width in pixels, which differs from the window's width on a HiDPI display.
        int width() const { return m_width; }

        /// The framebuffer's height in pixels.
        int height() const { return m_height; }

        /// The GLFW window, for code that links glfw itself.
        GLFWwindow* glfwWindow() const { return m_handle; }

    private:
        /**
         * @brief Make the window and give it to @p surface.
         *
         * The constructor ends GLFW again when this throws.
         */
        void open(const std::string& title, std::unique_ptr<WindowSurface> surface);

        /**
         * @brief Put the window in @p windowMode, on the monitor it is on, whatever mode it is in.
         *
         * @return False while the monitor shows no video mode: nothing changes then, which is logged once.
         */
        bool place(WindowMode windowMode);

        /// Set GLFW's cursor mode, and keep the pointer movement this causes out of the next poll's step.
        void applyCursor();

        /// Read the refresh rate of the monitor the window is on now.
        void readMonitor();

        /**
         * @brief Give @p input the keys and buttons kept since the last poll or pump, then GLFW's new events.
         *
         * A window that fills its monitor takes another once it has lost it, and fits it again as the focus comes back. A new size is logged once no event changes it any more.
         */
        void pollInto(InputState& input);

    private:
        GLFWwindow*                    m_handle = nullptr;
        std::unique_ptr<WindowSurface> m_surface;           ///< Destroyed before the window.
        InputState*                    m_input  = nullptr;  ///< The state a poll() or pump() is filling, or null between them.

        std::vector<std::pair<Key, bool>>         m_keysBetween;     ///< Keys that went down (true) or up between calls, for the next poll() or pump(). A window that loses the focus releases every key, so without this a key could stay down.
        std::vector<std::pair<MouseButton, bool>> m_buttonsBetween;  ///< The same for mouse buttons.

        bool m_closeHeard   = false;  ///< The close button was pressed since the last poll().
        bool m_closeClicked = false;  ///< What the last poll() found in m_closeHeard.

        int                 m_width  = 0;  ///< In framebuffer pixels.
        int                 m_height = 0;
        std::pair<int, int> m_loggedSize;  ///< The width and height that the log last named.

        int        m_windowWidth = 0;      ///< In screen coordinates, kept by callback.
        double     m_cursorX     = 0.0;    ///< In screen coordinates, kept by callback.
        double     m_cursorY     = 0.0;
        bool       m_warped      = false;  ///< Whether the window itself moved the pointer since the last poll(), which then counts it as no step.
        CursorMode m_cursorMode  = CursorMode::Normal;

        WindowMode m_mode        = WindowMode::Fullscreen;
        bool       m_minimized   = false;  ///< Kept by callback.
        bool       m_focused     = false;  ///< Kept by callback.
        bool       m_refocused   = false;  ///< The window got the focus since the last poll() or pump().
        bool       m_vsync       = false;
        int        m_refreshRate = 0;      ///< In Hz.
};

} // namespace Vkm::Platform
