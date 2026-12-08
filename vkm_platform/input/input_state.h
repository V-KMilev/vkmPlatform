#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "vkm_platform/input/key.h"

namespace Vkm::Platform {

/**
 * @brief One frame of the devices' state by the library's names: keys and buttons down, the pointer, the wheel, typed text and dropped files.
 *
 * Filled by Window::poll, or by a program or test with no window through the calls the window makes. What arrived in a frame is kept until endFrame(), which the loop calls as the frame ends, so every reader in the frame sees it. Main thread only, so unsynchronized.
 *
 * A key or button past the last (`Key::Count`, `MouseButton::Count`) is a caller's error.
 */
class InputState {
    public:
        InputState()  = default;
        ~InputState() = default;

        InputState(const InputState& other) = default;
        InputState& operator=(const InputState& other) = default;

        InputState(InputState && other) = default;
        InputState& operator=(InputState && other) = default;

    public:
        /// Whether @p key is held down.
        bool isKeyPressed(Key key) const;

        /// Whether @p key went down this frame, even if it is up again: a tap shorter than one poll.
        bool wasKeyStruck(Key key) const;

        /// Whether @p key, held as the last frame ended, was let go and struck again since: a release and a press one sample heard neither of, the level being down at both.
        bool wasKeyRestruck(Key key) const;

        /// Whether @p key went down or auto-repeated this frame.
        bool wasKeyTyped(Key key) const;

        /// Whether @p button is held down.
        bool isButtonPressed(MouseButton button) const;

        /// Whether @p button went down this frame, even if it is up again.
        bool wasButtonStruck(MouseButton button) const;

        /// Whether @p button, held as the last frame ended, was let go and struck again since.
        bool wasButtonRestruck(MouseButton button) const;

        /// Record whether @p key is held: one going down is struck, and a press of one already held is a repeat, typed and not struck.
        void setKey(Key key, bool pressed);

        /// Record whether @p button is held: one going down is struck.
        void setButton(MouseButton button, bool pressed);

        /// Add @p codepoint, a character the keyboard produced, to the frame's text.
        void addText(char32_t codepoint);

        /**
         * @brief Move the cursor to @p x, @p y, in the window's screen coordinates from its top left, adding the step it took to the frame's.
         *
         * The step is derived, so position and movement cannot disagree.
         */
        void moveTo(double x, double y);

        /// Put the cursor at @p x, @p y with no step, as the window moved it and not the user: the next moveTo() measures from here.
        void warpTo(double x, double y);

        /// Add @p yOffset notches, positive away from the viewer, to the frame's scroll.
        void addScroll(double yOffset);

        /// Add @p path, as the system named it, to the files dropped on the window this frame.
        void addDroppedFile(std::string path);

        /// End the frame: forget what arrived in it, and keep what is held for the restrikes.
        void endFrame();

        /// The characters typed this frame, oldest first, as UTF-32: layout, Shift and dead keys applied.
        const std::u32string& text() const { return m_text; }

        /// The cursor's X, in the window's screen coordinates from the left.
        double x() const { return m_x; }

        /// The cursor's Y, in the window's screen coordinates from the top.
        double y() const { return m_y; }

        /// The cursor's movement along X this frame, in screen coordinates.
        double deltaX() const { return m_deltaX; }

        /// The cursor's movement along Y this frame, in screen coordinates.
        double deltaY() const { return m_deltaY; }

        /// The notches the wheel turned this frame, positive away from the viewer.
        double scroll() const { return m_scrollY; }

        /// The files dropped on the window this frame, oldest drop first.
        const std::vector<std::string>& droppedFiles() const { return m_dropped; }

    private:
        static constexpr size_t KEYS    = static_cast<size_t>(Key::Count);
        static constexpr size_t BUTTONS = static_cast<size_t>(MouseButton::Count);

        bool m_keyState[KEYS]  = {};
        bool m_keyStruck[KEYS] = {};  ///< Went down this frame.
        bool m_keyTyped[KEYS]  = {};  ///< Went down or repeated this frame.
        bool m_keyHeld[KEYS]   = {};  ///< Down as the last frame ended.

        std::u32string m_text;  ///< Capacity reused.

        bool m_buttonState[BUTTONS]  = {};
        bool m_buttonStruck[BUTTONS] = {};  ///< Went down this frame.
        bool m_buttonHeld[BUTTONS]   = {};  ///< Down as the last frame ended.

        double m_x      = 0.0;
        double m_y      = 0.0;
        double m_deltaX = 0.0;
        double m_deltaY = 0.0;

        double m_scrollY = 0.0;

        std::vector<std::string> m_dropped;  ///< Capacity reused.
};

} // namespace Vkm::Platform
