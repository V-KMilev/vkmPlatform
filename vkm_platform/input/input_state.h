#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "vkm_platform/input/key.h"

namespace Vkm::Platform {

/**
 * @brief One frame of input: the keys and buttons that are down, the pointer, the wheel, the typed text and the dropped files.
 *
 * What arrives in a frame is kept until the loop calls endFrame(). For the main thread only.
 *
 * A key or button past the last, such as `Key::Count`, is the caller's error.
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

        /// Whether @p key went down this frame, even if it is already up again.
        bool wasKeyStruck(Key key) const;

        /**
         * @brief Whether @p key was down when the last frame ended, and was let go and pressed again since.
         *
         * isKeyPressed() cannot show this, because the key may be down at the end of both frames.
         */
        bool wasKeyRestruck(Key key) const;

        /// Whether @p key went down or auto-repeated this frame.
        bool wasKeyTyped(Key key) const;

        /// Whether @p button is held down.
        bool isButtonPressed(MouseButton button) const;

        /// Whether @p button went down this frame, even if it is up again.
        bool wasButtonStruck(MouseButton button) const;

        /// Whether @p button was down when the last frame ended, and was let go and pressed again since.
        bool wasButtonRestruck(MouseButton button) const;

        /**
         * @brief Record that @p key went down or up.
         *
         * A press of a key already held is a repeat: it counts as typed, but not as struck.
         */
        void setKey(Key key, bool pressed);

        /// Record that @p button went down or up.
        void setButton(MouseButton button, bool pressed);

        /// Add @p codepoint to this frame's text.
        void addText(char32_t codepoint);

        /**
         * @brief Move the cursor to @p x, @p y and add the step to this frame's movement.
         *
         * In the window's screen coordinates, from its top left.
         */
        void moveTo(double x, double y);

        /**
         * @brief Put the cursor at @p x, @p y without a step, because the window moved it and not the user.
         */
        void warpTo(double x, double y);

        /// Add @p yOffset wheel notches, positive away from the user, to this frame's scroll.
        void addScroll(double yOffset);

        /// Add @p path, a file dropped on the window this frame.
        void addDroppedFile(std::string path);

        /// End the frame: forget what arrived in it, and remember which keys and buttons are down.
        void endFrame();

        /// The characters typed this frame, oldest first, as UTF-32, with the keyboard layout applied.
        const std::u32string& text() const { return m_text; }

        /// The cursor's X, in the window's screen coordinates from the left.
        double x() const { return m_x; }

        /// The cursor's Y, in the window's screen coordinates from the top.
        double y() const { return m_y; }

        /// How far the cursor moved along X this frame, in screen coordinates, or in the mouse's own steps while the window's cursor is Disabled.
        double deltaX() const { return m_deltaX; }

        /// How far the cursor moved along Y this frame, in screen coordinates, or in the mouse's own steps while the window's cursor is Disabled.
        double deltaY() const { return m_deltaY; }

        /// How many notches the wheel turned this frame, positive away from the user.
        double scroll() const { return m_scrollY; }

        /// The files dropped on the window this frame, oldest first.
        const std::vector<std::string>& droppedFiles() const { return m_dropped; }

    private:
        static constexpr size_t KEYS    = static_cast<size_t>(Key::Count);
        static constexpr size_t BUTTONS = static_cast<size_t>(MouseButton::Count);

        bool m_keyState[KEYS]  = {};
        bool m_keyStruck[KEYS] = {};  ///< Went down this frame.
        bool m_keyTyped[KEYS]  = {};  ///< Went down or repeated this frame.
        bool m_keyHeld[KEYS]   = {};  ///< Was down when the last frame ended.

        std::u32string m_text;

        bool m_buttonState[BUTTONS]  = {};
        bool m_buttonStruck[BUTTONS] = {};  ///< Went down this frame.
        bool m_buttonHeld[BUTTONS]   = {};  ///< Was down when the last frame ended.

        double m_x      = 0.0;
        double m_y      = 0.0;
        double m_deltaX = 0.0;
        double m_deltaY = 0.0;

        double m_scrollY = 0.0;

        std::vector<std::string> m_dropped;
};

} // namespace Vkm::Platform
