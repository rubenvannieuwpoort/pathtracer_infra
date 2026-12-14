#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>
#include <format>
#include <source_location>
#include <stdexcept>
#include <string>
#include <vector>

struct GLFWwindow;

inline void vkCheck(VkResult result, std::source_location location = std::source_location::current())
{
    if (result != VK_SUCCESS)
    {
        throw std::runtime_error(std::format("Vulkan error {} at {}:{}", static_cast<int>(result),
                                             location.file_name(), location.line()));
    }
}

struct Swapchain
{
    VkSwapchainKHR handle = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkExtent2D extent = {};
    VkPresentModeKHR presentMode = VK_PRESENT_MODE_FIFO_KHR;
    uint32_t minImageCount = 0;
    std::vector<VkImage> images;
    std::vector<VkImageView> views;
    // Signalled when rendering to the image with the same index is done; waited on by present.
    std::vector<VkSemaphore> renderFinished;
};

// Owns the Vulkan instance, device, queue, window surface and swapchain.
class VulkanContext
{
public:
    static constexpr uint32_t kApiVersion = VK_API_VERSION_1_3;

    explicit VulkanContext(GLFWwindow* window);
    ~VulkanContext();
    VulkanContext(const VulkanContext&) = delete;
    VulkanContext& operator=(const VulkanContext&) = delete;

    // (Re)creates the swapchain to match the window's framebuffer size. Waits for the device to be idle.
    // Must not be called while the framebuffer has zero area (minimized window).
    void recreateSwapchain(bool vsync);

    VkShaderModule loadShaderModule(const std::string& path) const;
    uint32_t findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags properties) const;

    GLFWwindow* window() const { return m_window; }
    VkInstance instance() const { return m_instance; }
    VkPhysicalDevice physicalDevice() const { return m_physicalDevice; }
    VkDevice device() const { return m_device; }
    uint32_t queueFamily() const { return m_queueFamily; }
    VkQueue queue() const { return m_queue; }
    const Swapchain& swapchain() const { return m_swapchain; }
    const std::string& deviceName() const { return m_deviceName; }

private:
    void createInstance();
    void pickPhysicalDevice();
    void createDevice();
    void destroySwapchainResources(Swapchain& swapchain);

    GLFWwindow* m_window = nullptr;
    VkInstance m_instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT m_debugMessenger = VK_NULL_HANDLE;
    VkSurfaceKHR m_surface = VK_NULL_HANDLE;
    VkPhysicalDevice m_physicalDevice = VK_NULL_HANDLE;
    std::string m_deviceName;
    uint32_t m_queueFamily = 0;
    VkDevice m_device = VK_NULL_HANDLE;
    VkQueue m_queue = VK_NULL_HANDLE;
    Swapchain m_swapchain;
};
