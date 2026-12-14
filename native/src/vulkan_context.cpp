#include "vulkan_context.hpp"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <print>
#include <ranges>
#include <string_view>

namespace
{

#ifdef NDEBUG
constexpr bool kWantValidation = false;
#else
constexpr bool kWantValidation = true;
#endif

constexpr const char* kValidationLayer = "VK_LAYER_KHRONOS_validation";

bool hasExtension(const std::vector<VkExtensionProperties>& extensions, const char* name)
{
    return std::ranges::any_of(extensions, [&](const auto& e) { return std::strcmp(e.extensionName, name) == 0; });
}

std::vector<VkExtensionProperties> deviceExtensions(VkPhysicalDevice device)
{
    uint32_t count = 0;
    vkEnumerateDeviceExtensionProperties(device, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> extensions(count);
    vkEnumerateDeviceExtensionProperties(device, nullptr, &count, extensions.data());
    return extensions;
}

VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                             VkDebugUtilsMessageTypeFlagsEXT,
                                             const VkDebugUtilsMessengerCallbackDataEXT* data, void*)
{
    const char* label = severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? "error" : "warning";
    std::println(stderr, "[vulkan {}] {}", label, data->pMessage);
    return VK_FALSE;
}

} // namespace

VulkanContext::VulkanContext(GLFWwindow* window) : m_window(window)
{
    createInstance();
    vkCheck(glfwCreateWindowSurface(m_instance, m_window, nullptr, &m_surface));
    pickPhysicalDevice();
    createDevice();
}

VulkanContext::~VulkanContext()
{
    if (m_device)
    {
        vkDeviceWaitIdle(m_device);
        destroySwapchainResources(m_swapchain);
        vkDestroySwapchainKHR(m_device, m_swapchain.handle, nullptr);
        vkDestroyDevice(m_device, nullptr);
    }
    if (m_surface)
        vkDestroySurfaceKHR(m_instance, m_surface, nullptr);
    if (m_debugMessenger)
    {
        auto destroy = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(m_instance, "vkDestroyDebugUtilsMessengerEXT"));
        destroy(m_instance, m_debugMessenger, nullptr);
    }
    if (m_instance)
        vkDestroyInstance(m_instance, nullptr);
}

void VulkanContext::createInstance()
{
    uint32_t glfwExtensionCount = 0;
    const char** glfwExtensions = glfwGetRequiredInstanceExtensions(&glfwExtensionCount);
    if (!glfwExtensions)
        throw std::runtime_error("GLFW reports that Vulkan presentation is not supported");
    std::vector<const char*> extensions(glfwExtensions, glfwExtensions + glfwExtensionCount);

    uint32_t count = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> available(count);
    vkEnumerateInstanceExtensionProperties(nullptr, &count, available.data());

    VkInstanceCreateFlags flags = 0;
    // Needed to see non-conformant implementations such as MoltenVK on macOS.
    if (hasExtension(available, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME))
    {
        extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
        flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    }

    std::vector<const char*> layers;
    if (kWantValidation)
    {
        vkEnumerateInstanceLayerProperties(&count, nullptr);
        std::vector<VkLayerProperties> availableLayers(count);
        vkEnumerateInstanceLayerProperties(&count, availableLayers.data());
        bool hasValidation = std::ranges::any_of(
            availableLayers, [](const auto& l) { return std::strcmp(l.layerName, kValidationLayer) == 0; });
        if (hasValidation && hasExtension(available, VK_EXT_DEBUG_UTILS_EXTENSION_NAME))
        {
            layers.push_back(kValidationLayer);
            extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        }
        else
        {
            std::println(stderr, "Validation layer not available; continuing without it");
        }
    }

    VkApplicationInfo appInfo{
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "pathtracer",
        .apiVersion = kApiVersion,
    };
    VkDebugUtilsMessengerCreateInfoEXT debugInfo{
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
        .messageSeverity =
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
        .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                       VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
        .pfnUserCallback = debugCallback,
    };
    VkInstanceCreateInfo createInfo{
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pNext = layers.empty() ? nullptr : &debugInfo,
        .flags = flags,
        .pApplicationInfo = &appInfo,
        .enabledLayerCount = static_cast<uint32_t>(layers.size()),
        .ppEnabledLayerNames = layers.data(),
        .enabledExtensionCount = static_cast<uint32_t>(extensions.size()),
        .ppEnabledExtensionNames = extensions.data(),
    };
    VkResult result = vkCreateInstance(&createInfo, nullptr, &m_instance);
    if (result == VK_ERROR_LAYER_NOT_PRESENT)
    {
        // The layer is listed but its library failed to load (e.g. not on the dylib search path).
        std::println(stderr, "Validation layer failed to load; continuing without it");
        layers.clear();
        std::erase(extensions, std::string_view(VK_EXT_DEBUG_UTILS_EXTENSION_NAME));
        createInfo.pNext = nullptr;
        createInfo.enabledLayerCount = 0;
        createInfo.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
        result = vkCreateInstance(&createInfo, nullptr, &m_instance);
    }
    vkCheck(result);

    if (!layers.empty())
    {
        auto create = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(m_instance, "vkCreateDebugUtilsMessengerEXT"));
        vkCheck(create(m_instance, &debugInfo, nullptr, &m_debugMessenger));
    }
}

void VulkanContext::pickPhysicalDevice()
{
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(m_instance, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(m_instance, &count, devices.data());

    int bestScore = -1;
    for (VkPhysicalDevice device : devices)
    {
        VkPhysicalDeviceProperties properties;
        vkGetPhysicalDeviceProperties(device, &properties);
        if (properties.apiVersion < kApiVersion)
            continue;
        if (!hasExtension(deviceExtensions(device), VK_KHR_SWAPCHAIN_EXTENSION_NAME))
            continue;

        uint32_t familyCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(device, &familyCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(familyCount);
        vkGetPhysicalDeviceQueueFamilyProperties(device, &familyCount, families.data());

        // One queue that does everything keeps synchronization simple.
        constexpr VkQueueFlags kRequired = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
        for (uint32_t i = 0; i < familyCount; ++i)
        {
            VkBool32 canPresent = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(device, i, m_surface, &canPresent);
            if ((families[i].queueFlags & kRequired) != kRequired || !canPresent)
                continue;

            int score = properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU     ? 2
                        : properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 1
                                                                                           : 0;
            if (score > bestScore)
            {
                bestScore = score;
                m_physicalDevice = device;
                m_queueFamily = i;
                m_deviceName = properties.deviceName;
            }
            break;
        }
    }
    if (!m_physicalDevice)
        throw std::runtime_error("No Vulkan 1.3 device with graphics, compute and present support found");
    std::println("Using GPU: {}", m_deviceName);
}

void VulkanContext::createDevice()
{
    std::vector<const char*> extensions = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    auto available = deviceExtensions(m_physicalDevice);
    // Required by the spec whenever the implementation exposes it (MoltenVK).
    if (hasExtension(available, "VK_KHR_portability_subset"))
        extensions.push_back("VK_KHR_portability_subset");
    // Dear ImGui's Vulkan backend asks for this explicitly, even on Vulkan 1.3.
    if (hasExtension(available, VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME))
        extensions.push_back(VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME);

    VkPhysicalDeviceVulkan13Features features13{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .synchronization2 = VK_TRUE,
        .dynamicRendering = VK_TRUE,
    };
    VkPhysicalDeviceVulkan11Features features11{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
        .pNext = &features13,
        .shaderDrawParameters = VK_TRUE, // Slang's SV_VertexID lowering uses the DrawParameters capability.
    };
    VkPhysicalDeviceFeatures2 features{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        .pNext = &features11,
    };

    float priority = 1.0f;
    VkDeviceQueueCreateInfo queueInfo{
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = m_queueFamily,
        .queueCount = 1,
        .pQueuePriorities = &priority,
    };
    VkDeviceCreateInfo createInfo{
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .pNext = &features,
        .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &queueInfo,
        .enabledExtensionCount = static_cast<uint32_t>(extensions.size()),
        .ppEnabledExtensionNames = extensions.data(),
    };
    vkCheck(vkCreateDevice(m_physicalDevice, &createInfo, nullptr, &m_device));
    vkGetDeviceQueue(m_device, m_queueFamily, 0, &m_queue);
}

void VulkanContext::recreateSwapchain(bool vsync)
{
    vkDeviceWaitIdle(m_device);

    VkSurfaceCapabilitiesKHR caps;
    vkCheck(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(m_physicalDevice, m_surface, &caps));

    VkExtent2D extent = caps.currentExtent;
    if (extent.width == UINT32_MAX)
    {
        int width = 0, height = 0;
        glfwGetFramebufferSize(m_window, &width, &height);
        extent.width = std::clamp(static_cast<uint32_t>(width), caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height =
            std::clamp(static_cast<uint32_t>(height), caps.minImageExtent.height, caps.maxImageExtent.height);
    }

    uint32_t count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(m_physicalDevice, m_surface, &count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(m_physicalDevice, m_surface, &count, formats.data());
    // UNORM rather than SRGB: the present shader encodes sRGB itself, and ImGui expects a UNORM target.
    VkSurfaceFormatKHR format = formats.front();
    for (const auto& candidate : formats)
    {
        if ((candidate.format == VK_FORMAT_B8G8R8A8_UNORM || candidate.format == VK_FORMAT_R8G8B8A8_UNORM) &&
            candidate.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
        {
            format = candidate;
            break;
        }
    }

    vkGetPhysicalDeviceSurfacePresentModesKHR(m_physicalDevice, m_surface, &count, nullptr);
    std::vector<VkPresentModeKHR> modes(count);
    vkGetPhysicalDeviceSurfacePresentModesKHR(m_physicalDevice, m_surface, &count, modes.data());
    VkPresentModeKHR presentMode = VK_PRESENT_MODE_FIFO_KHR; // Always supported.
    if (!vsync)
    {
        for (VkPresentModeKHR preferred : {VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR})
        {
            if (std::ranges::contains(modes, preferred))
            {
                presentMode = preferred;
                break;
            }
        }
    }

    uint32_t minImageCount = caps.minImageCount + 1;
    if (caps.maxImageCount != 0)
        minImageCount = std::min(minImageCount, caps.maxImageCount);

    Swapchain old = std::move(m_swapchain);
    m_swapchain = {};

    VkSwapchainCreateInfoKHR createInfo{
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface = m_surface,
        .minImageCount = minImageCount,
        .imageFormat = format.format,
        .imageColorSpace = format.colorSpace,
        .imageExtent = extent,
        .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .preTransform = caps.currentTransform,
        .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        .presentMode = presentMode,
        .clipped = VK_TRUE,
        .oldSwapchain = old.handle,
    };
    vkCheck(vkCreateSwapchainKHR(m_device, &createInfo, nullptr, &m_swapchain.handle));

    destroySwapchainResources(old);
    vkDestroySwapchainKHR(m_device, old.handle, nullptr);

    m_swapchain.format = format.format;
    m_swapchain.extent = extent;
    m_swapchain.presentMode = presentMode;
    m_swapchain.minImageCount = minImageCount;

    vkGetSwapchainImagesKHR(m_device, m_swapchain.handle, &count, nullptr);
    m_swapchain.images.resize(count);
    vkGetSwapchainImagesKHR(m_device, m_swapchain.handle, &count, m_swapchain.images.data());

    for (VkImage image : m_swapchain.images)
    {
        VkImageViewCreateInfo viewInfo{
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = image,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = format.format,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
        };
        VkImageView view;
        vkCheck(vkCreateImageView(m_device, &viewInfo, nullptr, &view));
        m_swapchain.views.push_back(view);

        VkSemaphoreCreateInfo semaphoreInfo{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkSemaphore semaphore;
        vkCheck(vkCreateSemaphore(m_device, &semaphoreInfo, nullptr, &semaphore));
        m_swapchain.renderFinished.push_back(semaphore);
    }
}

void VulkanContext::destroySwapchainResources(Swapchain& swapchain)
{
    for (VkImageView view : swapchain.views)
        vkDestroyImageView(m_device, view, nullptr);
    for (VkSemaphore semaphore : swapchain.renderFinished)
        vkDestroySemaphore(m_device, semaphore, nullptr);
    swapchain.views.clear();
    swapchain.renderFinished.clear();
}

VkShaderModule VulkanContext::loadShaderModule(const std::string& path) const
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file)
        throw std::runtime_error(std::format("Failed to open shader '{}'", path));
    std::vector<uint32_t> code(static_cast<size_t>(file.tellg()) / sizeof(uint32_t));
    file.seekg(0);
    file.read(reinterpret_cast<char*>(code.data()), static_cast<std::streamsize>(code.size() * sizeof(uint32_t)));

    VkShaderModuleCreateInfo createInfo{
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = code.size() * sizeof(uint32_t),
        .pCode = code.data(),
    };
    VkShaderModule module;
    vkCheck(vkCreateShaderModule(m_device, &createInfo, nullptr, &module));
    return module;
}

uint32_t VulkanContext::findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags properties) const
{
    VkPhysicalDeviceMemoryProperties memory;
    vkGetPhysicalDeviceMemoryProperties(m_physicalDevice, &memory);
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
    {
        if ((typeBits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & properties) == properties)
            return i;
    }
    throw std::runtime_error("No suitable Vulkan memory type");
}
