#pragma once

#include "scene.hpp"
#include "vulkan_context.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>

struct ImDrawData;

// Runs the trace compute shader over the scene into an HDR radiance buffer, then draws it to the
// swapchain (tonemapped) with Dear ImGui on top.
class Renderer
{
public:
    // The scene's buffers are uploaded once; only its camera and sun may change between frames.
    Renderer(GLFWwindow* window, const std::filesystem::path& shaderDir, const Scene& scene);
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    void render(const Scene& scene, float time, ImDrawData* ui);

    bool vsync() const { return m_vsync; }
    void setVsync(bool vsync);

    const VulkanContext& context() const { return m_context; }
    VkExtent2D renderExtent() const { return m_context.swapchain().extent; }

private:
    static constexpr uint32_t kFramesInFlight = 2;

    struct Buffer
    {
        VkBuffer handle = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
    };

    struct Frame
    {
        VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
        VkFence inFlight = VK_NULL_HANDLE;
        VkSemaphore imageAvailable = VK_NULL_HANDLE;
    };

    void createPipelines(const std::filesystem::path& shaderDir);
    void initImGui();
    void recreateSizeDependentResources();
    Buffer createBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
                        VkMemoryPropertyFlags memoryProperties = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    Buffer uploadBuffer(std::span<const std::byte> data, VkBufferUsageFlags usage);
    void destroyBuffer(Buffer& buffer);
    void updateDescriptorSet();
    void recordCommands(VkCommandBuffer cmd, uint32_t imageIndex, const gpu::FrameParams& params, ImDrawData* ui);

    VulkanContext m_context;
    bool m_vsync = true;
    bool m_swapchainDirty = true;

    VkDescriptorSetLayout m_descriptorSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool m_descriptorPool = VK_NULL_HANDLE;
    VkDescriptorSet m_descriptorSet = VK_NULL_HANDLE;
    VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;
    VkPipeline m_tracePipeline = VK_NULL_HANDLE;
    VkPipeline m_presentPipeline = VK_NULL_HANDLE;

    Buffer m_paramsBuffer;
    Buffer m_radianceBuffer;
    std::array<Buffer, kSceneBufferCount> m_sceneBuffers;

    VkCommandPool m_commandPool = VK_NULL_HANDLE;
    std::array<Frame, kFramesInFlight> m_frames;
    uint32_t m_frameIndex = 0;   // Which slot of m_frames is in use.
    uint32_t m_frameCounter = 0; // Total frames rendered; passed to the shaders.
    VkExtent2D m_framebufferSize = {};
    VkFormat m_colorFormat = VK_FORMAT_UNDEFINED;
};
