#pragma once

#include <string>

struct GLFWwindow;

namespace Vkm::Platform {

/**
 * @brief What a window needs from the renderer that draws into it.
 *
 * It is the window's only tie to a graphics API. The surface sets its hints before the window is made, takes the window once it exists, and then presents each frame. The README shows the smallest one for OpenGL.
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
         * @brief Set the GLFW window hints this surface needs, after glfwInit() and before the window is created.
         *
         * @return The API and version asked for, such as "OpenGL 4.5 core", for the error when the window cannot be made.
         */
        virtual std::string hint() const = 0;

        /**
         * @brief Take the new window and load the graphics API on it, with vsync off.
         *
         * @param window Made with the hints from hint().
         * @throws std::runtime_error when the API cannot be loaded on it.
         */
        virtual void attach(GLFWwindow* window) = 0;

        /// Show the frame drawn into @p window, the one attach() took.
        virtual void present(GLFWwindow* window) = 0;

        /// Set whether presenting into @p window waits for the display's refresh.
        virtual void setVSync(GLFWwindow* window, bool enabled) = 0;
};

} // namespace Vkm::Platform
