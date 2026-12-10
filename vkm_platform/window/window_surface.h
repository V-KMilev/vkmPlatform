#pragma once

#include <string>

struct GLFWwindow;

namespace Vkm::Platform {

/**
 * @brief What a renderer asks of the window it draws into: the window's one tie to a graphics API.
 *
 * The window needs to know its surface before it exists - a context of some version, or none - and hands the window over once it does; presenting a frame and the swap interval are the API's too. A renderer implements it, and its program hands it to the Window it opens, so the window names no API.
 */
class WindowSurface {
    public:
        WindowSurface()          = default;
        virtual ~WindowSurface() = default;

        WindowSurface(const WindowSurface& other) = delete;
        WindowSurface& operator=(const WindowSurface& other) = delete;

        WindowSurface(WindowSurface && other) = delete;
        WindowSurface& operator=(WindowSurface && other) = delete;

    public:
        /**
         * @brief Ask GLFW for this surface, after glfwInit and before the window is created.
         *
         * @return The API and version asked for, as "OpenGL 4.5 core", which what the window throws names when it cannot be made.
         */
        virtual std::string hint() const = 0;

        /**
         * @brief Take the window it was hinted for and load the API on it, with vsync off.
         *
         * @param window The new window.
         * @throws std::runtime_error when the API cannot be loaded on it.
         */
        virtual void attach(GLFWwindow* window) = 0;

        /// Show the frame drawn into @p window, the one attach() took.
        virtual void present(GLFWwindow* window) = 0;

        /// Wait for the display's refresh before presenting into @p window, or not.
        virtual void setVSync(GLFWwindow* window, bool enabled) = 0;
};

} // namespace Vkm::Platform
