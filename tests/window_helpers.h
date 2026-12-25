#pragma once

// What the tests of vkm_platform/window/ share.

#include <stdexcept>
#include <string>

#include "vkm_platform/glfw_api.h"
#include "vkm_platform/window/window_surface.h"

namespace Vkm::PlatformTest {

enum class Behavior {
    Takes,
    Refuses,
    AsksTheImpossible
};

class TestSurface final : public Platform::WindowSurface {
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

} // namespace Vkm::PlatformTest
