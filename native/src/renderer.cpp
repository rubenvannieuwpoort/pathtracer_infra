#include "renderer.hpp"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_impl_vulkan.h>

#include <algorithm>
#include <cstring>

namespace
{

constexpr uint32_t kTraceWorkgroupSize = 8; // Matches [numthreads(8, 8, 1)] in trace.slang.
constexpr VkShaderStageFlags kShaderStages = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
constexpr uint32_t kBindingCount = gpu::kFirstSceneBufferBinding + kSceneBufferCount;
// Storage buffers can't be empty, so an empty scene buffer (e.g. no planes) still gets this much.
constexpr VkDeviceSize kMinSceneBufferSize = 256;

uint32_t divideRoundingUp(uint32_t value, uint32_t divisor)
{
    return (value + divisor - 1) / divisor;
}

} // namespace

Renderer::Renderer(GLFWwindow* window, const std::filesystem::path& shaderDir, const Scene& scene)
    : m_context(window)
{
    VkDevice device = m_context.device();

    recreateSizeDependentResources();
    m_colorFormat = m_context.swapchain().format;
    m_paramsBuffer = createBuffer(sizeof(gpu::FrameParams),
                                  VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);

    VkCommandPoolCreateInfo poolInfo{
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = m_context.queueFamily(),
    };
    vkCheck(vkCreateCommandPool(device, &poolInfo, nullptr, &m_commandPool));

    for (Frame& frame : m_frames)
    {
        VkCommandBufferAllocateInfo allocInfo{
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = m_commandPool,
            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        };
        vkCheck(vkAllocateCommandBuffers(device, &allocInfo, &frame.commandBuffer));

        VkFenceCreateInfo fenceInfo{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
        vkCheck(vkCreateFence(device, &fenceInfo, nullptr, &frame.inFlight));
        VkSemaphoreCreateInfo semaphoreInfo{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        vkCheck(vkCreateSemaphore(device, &semaphoreInfo, nullptr, &frame.imageAvailable));
    }

    auto sceneData = sceneBuffers(scene);
    for (size_t i = 0; i < kSceneBufferCount; ++i)
        m_sceneBuffers[i] = uploadBuffer(sceneData[i], VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);

    createPipelines(shaderDir);
    updateDescriptorSet();
    initImGui();
}

Renderer::~Renderer()
{
    VkDevice device = m_context.device();
    vkDeviceWaitIdle(device);

    ImGui_ImplVulkan_Shutdown();

    for (Frame& frame : m_frames)
    {
        vkDestroySemaphore(device, frame.imageAvailable, nullptr);
        vkDestroyFence(device, frame.inFlight, nullptr);
    }
    vkDestroyCommandPool(device, m_commandPool, nullptr);
    destroyBuffer(m_radianceBuffer);
    destroyBuffer(m_paramsBuffer);
    for (Buffer& buffer : m_sceneBuffers)
        destroyBuffer(buffer);
    vkDestroyPipeline(device, m_presentPipeline, nullptr);
    vkDestroyPipeline(device, m_tracePipeline, nullptr);
    vkDestroyPipelineLayout(device, m_pipelineLayout, nullptr);
    vkDestroyDescriptorPool(device, m_descriptorPool, nullptr);
    vkDestroyDescriptorSetLayout(device, m_descriptorSetLayout, nullptr);
}

void Renderer::createPipelines(const std::filesystem::path& shaderDir)
{
    VkDevice device = m_context.device();

    // Matches the [[vk::binding]]s in the shaders; see core/gpu_types.hpp.
    std::array<VkDescriptorSetLayoutBinding, kBindingCount> bindings;
    for (uint32_t i = 0; i < kBindingCount; ++i)
    {
        bindings[i] = {
            .binding = i,
            .descriptorType =
                i == gpu::kFrameParamsBinding ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptorCount = 1,
            // The scene is only traced in the compute shader.
            .stageFlags = i < gpu::kFirstSceneBufferBinding ? kShaderStages : VK_SHADER_STAGE_COMPUTE_BIT,
        };
    }
    VkDescriptorSetLayoutCreateInfo setLayoutInfo{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = kBindingCount,
        .pBindings = bindings.data(),
    };
    vkCheck(vkCreateDescriptorSetLayout(device, &setLayoutInfo, nullptr, &m_descriptorSetLayout));

    VkDescriptorPoolSize poolSizes[] = {
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kBindingCount - 1},
    };
    VkDescriptorPoolCreateInfo poolInfo{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1,
        .poolSizeCount = 2,
        .pPoolSizes = poolSizes,
    };
    vkCheck(vkCreateDescriptorPool(device, &poolInfo, nullptr, &m_descriptorPool));

    VkDescriptorSetAllocateInfo allocInfo{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = m_descriptorPool,
        .descriptorSetCount = 1,
        .pSetLayouts = &m_descriptorSetLayout,
    };
    vkCheck(vkAllocateDescriptorSets(device, &allocInfo, &m_descriptorSet));

    VkPipelineLayoutCreateInfo layoutInfo{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = &m_descriptorSetLayout,
    };
    vkCheck(vkCreatePipelineLayout(device, &layoutInfo, nullptr, &m_pipelineLayout));

    // Compute: trace.
    VkShaderModule traceModule = m_context.loadShaderModule((shaderDir / "trace.main.spv").string());
    VkComputePipelineCreateInfo computeInfo{
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage =
            {
                .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                .module = traceModule,
                .pName = "main",
            },
        .layout = m_pipelineLayout,
    };
    vkCheck(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &computeInfo, nullptr, &m_tracePipeline));
    vkDestroyShaderModule(device, traceModule, nullptr);

    // Graphics: fullscreen present.
    VkShaderModule vertexModule = m_context.loadShaderModule((shaderDir / "present.vsMain.spv").string());
    VkShaderModule fragmentModule = m_context.loadShaderModule((shaderDir / "present.fsMain.spv").string());
    VkPipelineShaderStageCreateInfo stages[] = {
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_VERTEX_BIT,
            .module = vertexModule,
            .pName = "vsMain",
        },
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
            .module = fragmentModule,
            .pName = "fsMain",
        },
    };
    VkPipelineVertexInputStateCreateInfo vertexInput{.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo inputAssembly{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
    };
    VkPipelineViewportStateCreateInfo viewport{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .scissorCount = 1,
    };
    VkPipelineRasterizationStateCreateInfo rasterization{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = VK_CULL_MODE_NONE,
        .lineWidth = 1.0f,
    };
    VkPipelineMultisampleStateCreateInfo multisample{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };
    VkPipelineColorBlendAttachmentState blendAttachment{
        .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                          VK_COLOR_COMPONENT_A_BIT,
    };
    VkPipelineColorBlendStateCreateInfo blend{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &blendAttachment,
    };
    VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 2,
        .pDynamicStates = dynamicStates,
    };
    VkPipelineRenderingCreateInfo rendering{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &m_colorFormat,
    };
    VkGraphicsPipelineCreateInfo graphicsInfo{
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext = &rendering,
        .stageCount = 2,
        .pStages = stages,
        .pVertexInputState = &vertexInput,
        .pInputAssemblyState = &inputAssembly,
        .pViewportState = &viewport,
        .pRasterizationState = &rasterization,
        .pMultisampleState = &multisample,
        .pColorBlendState = &blend,
        .pDynamicState = &dynamic,
        .layout = m_pipelineLayout,
    };
    vkCheck(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &graphicsInfo, nullptr, &m_presentPipeline));
    vkDestroyShaderModule(device, vertexModule, nullptr);
    vkDestroyShaderModule(device, fragmentModule, nullptr);
}

void Renderer::initImGui()
{
    const Swapchain& swapchain = m_context.swapchain();
    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion = VulkanContext::kApiVersion;
    info.Instance = m_context.instance();
    info.PhysicalDevice = m_context.physicalDevice();
    info.Device = m_context.device();
    info.QueueFamily = m_context.queueFamily();
    info.Queue = m_context.queue();
    info.DescriptorPoolSize = 2 * IMGUI_IMPL_VULKAN_MINIMUM_SAMPLED_IMAGE_POOL_SIZE;
    info.MinImageCount = swapchain.minImageCount;
    info.ImageCount = static_cast<uint32_t>(swapchain.images.size());
    info.UseDynamicRendering = true;
    info.PipelineInfoMain.PipelineRenderingCreateInfo = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &m_colorFormat,
    };
    info.CheckVkResultFn = [](VkResult result) { vkCheck(result); };
    if (!ImGui_ImplVulkan_Init(&info))
        throw std::runtime_error("Failed to initialize the Dear ImGui Vulkan backend");
}

void Renderer::setVsync(bool vsync)
{
    if (vsync != m_vsync)
    {
        m_vsync = vsync;
        m_swapchainDirty = true;
    }
}

void Renderer::recreateSizeDependentResources()
{
    int width = 0, height = 0;
    glfwGetFramebufferSize(m_context.window(), &width, &height);
    m_framebufferSize = {static_cast<uint32_t>(width), static_cast<uint32_t>(height)};

    m_context.recreateSwapchain(m_vsync); // Waits for the device to be idle.
    if (m_context.swapchain().format != m_colorFormat && m_colorFormat != VK_FORMAT_UNDEFINED)
        throw std::runtime_error("Swapchain format changed; pipelines would need to be rebuilt");

    VkExtent2D extent = m_context.swapchain().extent;
    destroyBuffer(m_radianceBuffer);
    m_radianceBuffer = createBuffer(VkDeviceSize{extent.width} * extent.height * 4 * sizeof(float),
                                    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);

    // The descriptor set and ImGui don't exist yet during construction.
    if (m_descriptorSet)
        updateDescriptorSet();
    if (ImGui::GetIO().BackendRendererUserData)
        ImGui_ImplVulkan_SetMinImageCount(m_context.swapchain().minImageCount);

    m_swapchainDirty = false;
}

void Renderer::updateDescriptorSet()
{
    std::array<VkDescriptorBufferInfo, kBindingCount> infos;
    infos[gpu::kFrameParamsBinding] = {m_paramsBuffer.handle, 0, VK_WHOLE_SIZE};
    infos[gpu::kRadianceBinding] = {m_radianceBuffer.handle, 0, VK_WHOLE_SIZE};
    for (size_t i = 0; i < kSceneBufferCount; ++i)
        infos[gpu::kFirstSceneBufferBinding + i] = {m_sceneBuffers[i].handle, 0, VK_WHOLE_SIZE};

    std::array<VkWriteDescriptorSet, kBindingCount> writes;
    for (uint32_t i = 0; i < kBindingCount; ++i)
    {
        writes[i] = {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = m_descriptorSet,
            .dstBinding = i,
            .descriptorCount = 1,
            .descriptorType =
                i == gpu::kFrameParamsBinding ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .pBufferInfo = &infos[i],
        };
    }
    vkUpdateDescriptorSets(m_context.device(), kBindingCount, writes.data(), 0, nullptr);
}

Renderer::Buffer Renderer::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
                                        VkMemoryPropertyFlags memoryProperties)
{
    VkDevice device = m_context.device();
    Buffer buffer;
    VkBufferCreateInfo bufferInfo{
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = size,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    vkCheck(vkCreateBuffer(device, &bufferInfo, nullptr, &buffer.handle));

    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(device, buffer.handle, &requirements);
    VkMemoryAllocateInfo allocInfo{
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = requirements.size,
        .memoryTypeIndex = m_context.findMemoryType(requirements.memoryTypeBits, memoryProperties),
    };
    vkCheck(vkAllocateMemory(device, &allocInfo, nullptr, &buffer.memory));
    vkCheck(vkBindBufferMemory(device, buffer.handle, buffer.memory, 0));
    return buffer;
}

// Creates a device-local buffer with the given contents, copied through a staging buffer. Blocks until done.
Renderer::Buffer Renderer::uploadBuffer(std::span<const std::byte> data, VkBufferUsageFlags usage)
{
    VkDevice device = m_context.device();
    Buffer buffer = createBuffer(std::max<VkDeviceSize>(data.size(), kMinSceneBufferSize),
                                 usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    if (data.empty())
        return buffer;

    Buffer staging = createBuffer(data.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    void* mapped = nullptr;
    vkCheck(vkMapMemory(device, staging.memory, 0, VK_WHOLE_SIZE, 0, &mapped));
    std::memcpy(mapped, data.data(), data.size());
    vkUnmapMemory(device, staging.memory);

    VkCommandBufferAllocateInfo allocInfo{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = m_commandPool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    VkCommandBuffer cmd;
    vkCheck(vkAllocateCommandBuffers(device, &allocInfo, &cmd));
    VkCommandBufferBeginInfo beginInfo{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    vkCheck(vkBeginCommandBuffer(cmd, &beginInfo));
    VkBufferCopy region{0, 0, data.size()};
    vkCmdCopyBuffer(cmd, staging.handle, buffer.handle, 1, &region);
    vkCheck(vkEndCommandBuffer(cmd));

    // Waiting for the queue to go idle also makes the copy visible to every later submission.
    VkCommandBufferSubmitInfo commandInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = cmd};
    VkSubmitInfo2 submitInfo{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
        .commandBufferInfoCount = 1,
        .pCommandBufferInfos = &commandInfo,
    };
    vkCheck(vkQueueSubmit2(m_context.queue(), 1, &submitInfo, VK_NULL_HANDLE));
    vkCheck(vkQueueWaitIdle(m_context.queue()));

    vkFreeCommandBuffers(device, m_commandPool, 1, &cmd);
    destroyBuffer(staging);
    return buffer;
}

void Renderer::destroyBuffer(Buffer& buffer)
{
    vkDestroyBuffer(m_context.device(), buffer.handle, nullptr);
    vkFreeMemory(m_context.device(), buffer.memory, nullptr);
    buffer = {};
}

void Renderer::render(const Scene& scene, float time, ImDrawData* ui)
{
    VkDevice device = m_context.device();

    // Not every platform reports VK_ERROR_OUT_OF_DATE_KHR on resize, so also poll the window size.
    int width = 0, height = 0;
    glfwGetFramebufferSize(m_context.window(), &width, &height);
    if (width == 0 || height == 0)
        return;
    if (static_cast<uint32_t>(width) != m_framebufferSize.width ||
        static_cast<uint32_t>(height) != m_framebufferSize.height)
        m_swapchainDirty = true;
    if (m_swapchainDirty)
        recreateSizeDependentResources();

    Frame& frame = m_frames[m_frameIndex];
    vkCheck(vkWaitForFences(device, 1, &frame.inFlight, VK_TRUE, UINT64_MAX));

    uint32_t imageIndex = 0;
    VkResult acquired = vkAcquireNextImageKHR(device, m_context.swapchain().handle, UINT64_MAX,
                                              frame.imageAvailable, VK_NULL_HANDLE, &imageIndex);
    if (acquired == VK_ERROR_OUT_OF_DATE_KHR)
    {
        m_swapchainDirty = true;
        return;
    }
    if (acquired == VK_SUBOPTIMAL_KHR)
        m_swapchainDirty = true;
    else
        vkCheck(acquired);

    vkCheck(vkResetFences(device, 1, &frame.inFlight));

    VkExtent2D extent = m_context.swapchain().extent;
    gpu::FrameParams params = makeFrameParams(scene, extent.width, extent.height, time, m_frameCounter++);
    vkCheck(vkResetCommandBuffer(frame.commandBuffer, 0));
    recordCommands(frame.commandBuffer, imageIndex, params, ui);

    VkSemaphore renderFinished = m_context.swapchain().renderFinished[imageIndex];
    VkSemaphoreSubmitInfo waitInfo{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .semaphore = frame.imageAvailable,
        .stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, // The compute pass may start before acquire.
    };
    VkSemaphoreSubmitInfo signalInfo{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .semaphore = renderFinished,
        .stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
    };
    VkCommandBufferSubmitInfo commandInfo{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
        .commandBuffer = frame.commandBuffer,
    };
    VkSubmitInfo2 submitInfo{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
        .waitSemaphoreInfoCount = 1,
        .pWaitSemaphoreInfos = &waitInfo,
        .commandBufferInfoCount = 1,
        .pCommandBufferInfos = &commandInfo,
        .signalSemaphoreInfoCount = 1,
        .pSignalSemaphoreInfos = &signalInfo,
    };
    vkCheck(vkQueueSubmit2(m_context.queue(), 1, &submitInfo, frame.inFlight));

    VkSwapchainKHR swapchain = m_context.swapchain().handle;
    VkPresentInfoKHR presentInfo{
        .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &renderFinished,
        .swapchainCount = 1,
        .pSwapchains = &swapchain,
        .pImageIndices = &imageIndex,
    };
    VkResult presented = vkQueuePresentKHR(m_context.queue(), &presentInfo);
    if (presented == VK_ERROR_OUT_OF_DATE_KHR || presented == VK_SUBOPTIMAL_KHR)
        m_swapchainDirty = true;
    else
        vkCheck(presented);

    m_frameIndex = (m_frameIndex + 1) % kFramesInFlight;
}

void Renderer::recordCommands(VkCommandBuffer cmd, uint32_t imageIndex, const gpu::FrameParams& params, ImDrawData* ui)
{
    VkCommandBufferBeginInfo beginInfo{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    vkCheck(vkBeginCommandBuffer(cmd, &beginInfo));

    // The previous frame's shaders must be done with the params buffer (read) and the radiance buffer (read/write)
    // before this frame overwrites the params and traces.
    VkMemoryBarrier2 beforeFrame{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
        .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
    };
    VkDependencyInfo beforeFrameDependency{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .memoryBarrierCount = 1,
        .pMemoryBarriers = &beforeFrame,
    };
    vkCmdPipelineBarrier2(cmd, &beforeFrameDependency);

    // Inline update in the command stream, so one buffer serves all frames in flight (like queue.writeBuffer on the web).
    vkCmdUpdateBuffer(cmd, m_paramsBuffer.handle, 0, sizeof(params), &params);
    VkMemoryBarrier2 paramsUpdated{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
        .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
        .dstAccessMask = VK_ACCESS_2_UNIFORM_READ_BIT,
    };
    VkDependencyInfo paramsUpdatedDependency{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .memoryBarrierCount = 1,
        .pMemoryBarriers = &paramsUpdated,
    };
    vkCmdPipelineBarrier2(cmd, &paramsUpdatedDependency);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_tracePipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipelineLayout, 0, 1, &m_descriptorSet, 0, nullptr);
    vkCmdDispatch(cmd, divideRoundingUp(params.resolution[0], kTraceWorkgroupSize),
                  divideRoundingUp(params.resolution[1], kTraceWorkgroupSize), 1);

    VkImage image = m_context.swapchain().images[imageIndex];
    VkMemoryBarrier2 traceToPresent{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
        .dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT,
    };
    VkImageMemoryBarrier2 toAttachment{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
        .srcAccessMask = VK_ACCESS_2_NONE,
        .dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
        .dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .image = image,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    VkDependencyInfo beforePresentDependency{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .memoryBarrierCount = 1,
        .pMemoryBarriers = &traceToPresent,
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &toAttachment,
    };
    vkCmdPipelineBarrier2(cmd, &beforePresentDependency);

    VkRenderingAttachmentInfo colorAttachment{
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = m_context.swapchain().views[imageIndex],
        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, // The fullscreen triangle covers every pixel.
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
    };
    VkExtent2D extent{params.resolution[0], params.resolution[1]};
    VkRenderingInfo renderingInfo{
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea = {{0, 0}, extent},
        .layerCount = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments = &colorAttachment,
    };
    vkCmdBeginRendering(cmd, &renderingInfo);

    VkViewport viewport{0.0f, 0.0f, static_cast<float>(extent.width), static_cast<float>(extent.height), 0.0f, 1.0f};
    VkRect2D scissor{{0, 0}, extent};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_presentPipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipelineLayout, 0, 1, &m_descriptorSet, 0,
                            nullptr);
    vkCmdDraw(cmd, 3, 1, 0, 0);

    if (ui)
        ImGui_ImplVulkan_RenderDrawData(ui, cmd);

    vkCmdEndRendering(cmd);

    VkImageMemoryBarrier2 toPresent{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
        .srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_NONE,
        .dstAccessMask = VK_ACCESS_2_NONE,
        .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
        .image = image,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    VkDependencyInfo afterRenderingDependency{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &toPresent,
    };
    vkCmdPipelineBarrier2(cmd, &afterRenderingDependency);

    vkCheck(vkEndCommandBuffer(cmd));
}
