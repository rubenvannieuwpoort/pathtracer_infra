#include "renderer.hpp"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_vulkan.h>

#include <cstdlib>
#include <exception>
#include <filesystem>
#include <memory>
#include <print>

namespace
{

class App
{
public:
    App(GLFWwindow* window, const std::filesystem::path& shaderDir)
        : m_window(window), m_scene(makeDemoScene()), m_renderer(window, shaderDir, m_scene)
    {
        glfwSetWindowUserPointer(window, this);
        // On macOS the event loop blocks during a live resize; render from the refresh callback so the
        // contents keep up with the window instead of being stretched.
        glfwSetWindowRefreshCallback(window, [](GLFWwindow* w) { static_cast<App*>(glfwGetWindowUserPointer(w))->frame(); });
        m_lastTime = glfwGetTime();
    }

    void run()
    {
        while (!glfwWindowShouldClose(m_window))
        {
            glfwPollEvents();
            frame();
        }
    }

private:
    void frame()
    {
        int width = 0, height = 0;
        glfwGetFramebufferSize(m_window, &width, &height);
        if (width == 0 || height == 0)
        {
            glfwWaitEvents(); // Minimized: nothing to draw.
            return;
        }

        double now = glfwGetTime();
        double dt = now - m_lastTime;
        m_lastTime = now;
        if (!m_paused)
            m_sceneTime += dt;

        ImGui_ImplVulkan_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();
        drawUi();
        ImGui::Render();

        animateDemoScene(m_scene, static_cast<float>(m_sceneTime));
        m_renderer.render(m_scene, static_cast<float>(m_sceneTime), ImGui::GetDrawData());
    }

    void drawUi()
    {
        const ImGuiIO& io = ImGui::GetIO();
        ImGui::SetNextWindowPos({10.0f, 10.0f}, ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.6f);
        constexpr ImGuiWindowFlags kOverlayFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove;
        if (ImGui::Begin("Stats", nullptr, kOverlayFlags))
        {
            VkExtent2D extent = m_renderer.renderExtent();
            ImGui::Text("%.1f FPS (%.2f ms)", io.Framerate, 1000.0f / io.Framerate);
            ImGui::Text("%u x %u", extent.width, extent.height);
            ImGui::TextDisabled("%s", m_renderer.context().deviceName().c_str());
            ImGui::Separator();
            bool vsync = m_renderer.vsync();
            if (ImGui::Checkbox("VSync", &vsync))
                m_renderer.setVsync(vsync);
            ImGui::Checkbox("Pause", &m_paused);
        }
        ImGui::End();
    }

    GLFWwindow* m_window;
    Scene m_scene; // Must be initialized before m_renderer, which uploads it.
    Renderer m_renderer;
    double m_lastTime = 0.0;
    double m_sceneTime = 0.0;
    bool m_paused = false;
};

struct GlfwWindowDeleter
{
    void operator()(GLFWwindow* window) const { glfwDestroyWindow(window); }
};

} // namespace

int main(int, char** argv)
{
    glfwSetErrorCallback([](int code, const char* message) { std::println(stderr, "GLFW error {}: {}", code, message); });
    if (!glfwInit())
        return EXIT_FAILURE;

    int status = EXIT_SUCCESS;
    try
    {
        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
        glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);
        std::unique_ptr<GLFWwindow, GlfwWindowDeleter> window(
            glfwCreateWindow(1280, 720, "Path tracer", nullptr, nullptr));
        if (!window)
            throw std::runtime_error("Failed to create window");

        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::StyleColorsDark();
        ImGui_ImplGlfw_InitForVulkan(window.get(), true);
        {
            // Shaders are compiled next to the executable.
            auto shaderDir = std::filesystem::canonical(argv[0]).parent_path() / "shaders";
            App app(window.get(), shaderDir);
            app.run();
        }
        ImGui_ImplGlfw_Shutdown();
        ImGui::DestroyContext();
    }
    catch (const std::exception& e)
    {
        std::println(stderr, "Fatal: {}", e.what());
        status = EXIT_FAILURE;
    }

    glfwTerminate();
    return status;
}
