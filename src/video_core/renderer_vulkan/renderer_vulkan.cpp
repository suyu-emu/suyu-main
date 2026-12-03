// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <fmt/ranges.h>

#include "common/logging.h"
#include <ranges>
#include "common/scope_exit.h"
#include "common/settings.h"
#include "common/thread.h"
#include "core/core_timing.h"
#include "core/frontend/graphics_context.h"
#include "video_core/capture.h"
#include "video_core/gpu.h"
#include "video_core/present.h"
#include "video_core/renderer_vulkan/present/util.h"
#include "video_core/renderer_vulkan/renderer_vulkan.h"
#include "video_core/renderer_vulkan/vk_blit_screen.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_state_tracker.h"
#include "video_core/renderer_vulkan/vk_swapchain.h"
#include "video_core/textures/decoders.h"
#include "video_core/vulkan_common/vulkan_debug_callback.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_external.h"
#include "video_core/vulkan_common/vulkan_instance.h"
#include "video_core/vulkan_common/vulkan_library.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"
#include "video_core/vulkan_common/vulkan_surface.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"
#ifdef __ANDROID__
#include <jni.h>
#endif
namespace Vulkan {
namespace {

constexpr VkExtent2D CaptureImageSize{
    .width = VideoCore::Capture::LinearWidth,
    .height = VideoCore::Capture::LinearHeight,
};

constexpr VkExtent3D CaptureImageExtent{
    .width = VideoCore::Capture::LinearWidth,
    .height = VideoCore::Capture::LinearHeight,
    .depth = VideoCore::Capture::LinearDepth,
};

constexpr VkFormat CaptureFormat = VK_FORMAT_A8B8G8R8_UNORM_PACK32;

std::string GetReadableVersion(u32 version) {
    return fmt::format("{}.{}.{}", VK_VERSION_MAJOR(version), VK_VERSION_MINOR(version),
                       VK_VERSION_PATCH(version));
}

std::string GetDriverVersion(const Device& device) {
    // Extracted from
    // https://github.com/SaschaWillems/vulkan.gpuinfo.org/blob/5dddea46ea1120b0df14eef8f15ff8e318e35462/functions.php#L308-L314
    const u32 version = device.GetDriverVersion();

    if (device.GetDriverID() == VK_DRIVER_ID_NVIDIA_PROPRIETARY) {
        const u32 major = (version >> 22) & 0x3ff;
        const u32 minor = (version >> 14) & 0x0ff;
        const u32 secondary = (version >> 6) & 0x0ff;
        const u32 tertiary = version & 0x003f;
        return fmt::format("{}.{}.{}.{}", major, minor, secondary, tertiary);
    }
    if (device.GetDriverID() == VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS) {
        const u32 major = version >> 14;
        const u32 minor = version & 0x3fff;
        return fmt::format("{}.{}", major, minor);
    }
    return GetReadableVersion(version);
}

std::string BuildCommaSeparatedExtensions(
    const std::set<std::string, std::less<>>& available_extensions) {
    return fmt::format("{}", fmt::join(available_extensions, ","));
}

VKAPI_ATTR void VKAPI_CALL ExternalDestroyInstance(VkInstance, const VkAllocationCallbacks*) {}

/// The frontend's instance (External::IsActive()), left for the frontend to destroy, or one of
/// the renderer's own.
vk::Instance CreateRendererInstance(const Common::DynamicLibrary& library,
                                    vk::InstanceDispatch& dld,
                                    Core::Frontend::WindowSystemType window_type) {
    if (!External::IsActive()) {
        return CreateInstance(library, dld, VK_API_VERSION_1_1, window_type,
                              Settings::values.renderer_debug.GetValue());
    }
    const auto& context = External::GetContext();
    dld.vkGetInstanceProcAddr = context.get_instance_proc_addr;
    if (!vk::Load(dld) || !vk::Load(context.instance, dld)) {
        LOG_ERROR(Render_Vulkan, "Failed to load the frontend's Vulkan instance functions");
        throw vk::Exception(VK_ERROR_INITIALIZATION_FAILED);
    }
    dld.vkDestroyInstance = ExternalDestroyInstance;
    return vk::Instance(context.instance, dld);
}

} // Anonymous namespace

Device CreateDevice(const vk::Instance& instance, const vk::InstanceDispatch& dld, VkSurfaceKHR surface) {
    if (External::IsActive()) {
        // The physical device the frontend presents with
        const vk::PhysicalDevice physical_device(External::GetContext().gpu, dld);
        return Device(*instance, physical_device, surface, dld);
    }
    const std::vector<VkPhysicalDevice> devices = instance.EnumeratePhysicalDevices();
    const u32 device_index = Settings::values.vulkan_device.GetValue();
    if (device_index >= u32(devices.size())) {
        LOG_ERROR(Render_Vulkan, "Invalid device index {}!", device_index);
        throw vk::Exception(VK_ERROR_INITIALIZATION_FAILED);
    }
    const vk::PhysicalDevice physical_device(devices[device_index], dld);
    return Device(*instance, physical_device, surface, dld);
}

RendererVulkan::RendererVulkan(Core::Frontend::EmuWindow& emu_window,
                               Tegra::MaxwellDeviceMemoryManager& device_memory_,
                               Tegra::GPU& gpu_,
                               std::unique_ptr<Core::Frontend::GraphicsContext> context_)
try
    : RendererBase(emu_window, std::move(context_))
    , device_memory(device_memory_)
    , gpu(gpu_)
    , library(OpenLibrary(context.get()))
    , dld()
    // Create raw Vulkan instance first
    , instance(CreateRendererInstance(*library, dld, render_window.GetWindowInfo().type))
    // Create debug messenger if debug is enabled
    , debug_messenger(Settings::values.renderer_debug ? CreateDebugUtilsCallback(instance)
                                                    : vk::DebugUtilsMessenger{})
    // Create surface
    , surface(CreateSurface(instance, render_window.GetWindowInfo()))
    , device(CreateDevice(instance, dld, *surface))
    , memory_allocator(device)
    , state_tracker()
    , scheduler(device, state_tracker)
    , swapchain(*surface,
                device,
                scheduler,
               render_window.GetFramebufferLayout().width,
               render_window.GetFramebufferLayout().height)
    , present_manager(instance,
                      render_window,
                      device,
                      memory_allocator,
                      scheduler,
                      swapchain,
                      surface)
    , blit_swapchain(device_memory,
                   device,
                   memory_allocator,
                   present_manager,
                   scheduler,
                   PresentFiltersForDisplay)
    , blit_capture(device_memory,
                   device,
                   memory_allocator,
                   present_manager,
                   scheduler,
                   PresentFiltersForDisplay)
    , blit_applet(device_memory,
                  device,
                  memory_allocator,
                  present_manager,
                  scheduler,
                  PresentFiltersForAppletCapture)
    , rasterizer(render_window, gpu, device_memory, device, memory_allocator, state_tracker, scheduler) {

    is_headless = (render_window.GetWindowInfo().type == Core::Frontend::WindowSystemType::Headless);
    if (is_headless && !External::IsActive()) {
        headless_readback_thread = std::jthread(
            [this](std::stop_token stop_token) { HeadlessReadbackLoop(stop_token); });
    }

    if (External::IsActive()) {
        auto& external = External::GetContext();
        external.device = *device.GetLogical();
        external.queue = *device.GetGraphicsQueue();
        external.queue_family = device.GetGraphicsFamily();
    }

    if (Settings::values.renderer_force_max_clock.GetValue() && device.ShouldBoostClocks()) {
        turbo_mode.emplace(instance, dld);
        scheduler.RegisterOnSubmit([this] { turbo_mode->QueueSubmitted(); });
    }

    Report();
} catch (const vk::Exception& exception) {
    LOG_ERROR(Render_Vulkan, "Vulkan initialization failed with error: {}", exception.what());
    throw std::runtime_error{fmt::format("Vulkan initialization error {}", exception.what())};
}

RendererVulkan::~RendererVulkan() {
    scheduler.RegisterOnSubmit([] {});
    void(device.GetLogical().WaitIdle());
}

void RendererVulkan::Composite(std::span<const Tegra::FramebufferConfig> framebuffers) {
    if (is_headless) {
        RenderAppletCaptureLayer(framebuffers);
        CompositeHeadless(framebuffers);
        return;
    }

    SCOPE_EXIT {
        render_window.OnFrameDisplayed();
    };

    try {
        RenderAppletCaptureLayer(framebuffers);
    } catch (const vk::Exception& e) {
        // The capture layer runs on the GPU thread with no other handler above
        // it; an uncaught Vulkan error here (e.g. MoltenVK device loss) used to
        // std::terminate the emulator mid-game on macOS. Skip the frame instead.
        LOG_ERROR(Render_Vulkan, "Skipping applet capture layer after Vulkan error: {}", e.what());
        gpu.RendererFrameEndNotify();
        rasterizer.TickFrame();
        return;
    } catch (const std::exception& e) {
        LOG_ERROR(Render_Vulkan, "Skipping applet capture layer after error: {}", e.what());
        gpu.RendererFrameEndNotify();
        rasterizer.TickFrame();
        return;
    }

    if (!render_window.IsShown()) {
        return;
    }

    try {
        RenderScreenshot(framebuffers);
        Frame* frame = present_manager.GetRenderFrame();

        scheduler.RequestOutsideRenderPassOperationContext();
        blit_swapchain.DrawToFrame(device, rasterizer, frame, framebuffers,
                                   render_window.GetFramebufferLayout(), swapchain.GetImageCount(),
                                   swapchain.GetImageViewFormat());
        scheduler.Flush(*frame->render_ready);
        present_manager.Present(frame);
    } catch (const vk::Exception& e) {
        // Present runs on the GPU thread; MoltenVK swapchain/present errors
        // (out-of-date, suboptimal, device loss on resize/display change) must
        // skip the frame, not terminate the process.
        LOG_ERROR(Render_Vulkan, "Skipping present after Vulkan error: {}", e.what());
    } catch (const std::exception& e) {
        LOG_ERROR(Render_Vulkan, "Skipping present after error: {}", e.what());
    }

    gpu.RendererFrameEndNotify();
    rasterizer.TickFrame();
}

void RendererVulkan::CompositeHeadless(std::span<const Tegra::FramebufferConfig> framebuffers) {
    static unsigned headless_composite_count = 0;
    ++headless_composite_count;
    if (headless_composite_count <= 5 || (headless_composite_count % 60) == 0) {
        LOG_INFO(Render_Vulkan, "Headless Composite #{}, {} framebuffer layers",
                 headless_composite_count, framebuffers.size());
        fprintf(stderr, "[suyu-vulkan] Headless Composite #%u, %zu layers\n",
                headless_composite_count, framebuffers.size());
        fflush(stderr);
    }

    RenderScreenshot(framebuffers);

    if (External::IsActive()) {
        PresentExternal(framebuffers);
        render_window.OnFrameDisplayed();
    } else if (!framebuffers.empty()) {
        const Layout::FramebufferLayout layout{render_window.GetFramebufferLayout()};
        HeadlessSlot& slot = headless_slots[headless_slot_index];
        {
            std::unique_lock lock{headless_slot_mutex};
            headless_slot_cv.wait(lock, [&slot] { return !slot.busy; });
        }

        const VkDeviceSize buffer_size = VkDeviceSize{layout.width} * layout.height * 4;
        if (slot.buffer_size != buffer_size) {
            slot.buffer = CreateWrappedBuffer(memory_allocator, buffer_size, MemoryUsage::Download);
            slot.buffer_size = buffer_size;
        }

        // Drawing to a frame of a new size recreates it and waits for the device to go idle, so
        // each slot keeps its frame instead of drawing to a new one every time
        blit_swapchain.DrawToFrame(device, rasterizer, &slot.frame, framebuffers, layout,
                                   NUM_HEADLESS_SLOTS, VK_FORMAT_B8G8R8A8_UNORM);
        scheduler.RequestOutsideRenderPassOperationContext();
        scheduler.Record([image = *slot.frame.image, buffer = *slot.buffer,
                          extent = VkExtent3D{layout.width, layout.height, 1}](
                             vk::CommandBuffer cmdbuf) {
            DownloadColorImage(cmdbuf, image, buffer, extent);
        });
        slot.width = layout.width;
        slot.height = layout.height;
        slot.tick = scheduler.Flush();
        {
            std::scoped_lock lock{headless_slot_mutex};
            slot.busy = true;
            headless_readback_queue.push_back(headless_slot_index);
        }
        headless_slot_cv.notify_all();
        headless_slot_index = (headless_slot_index + 1) % NUM_HEADLESS_SLOTS;
    }

    gpu.RendererFrameEndNotify();
    rasterizer.TickFrame();
}

void RendererVulkan::HeadlessReadbackLoop(std::stop_token stop_token) {
    Common::SetCurrentThreadName("VulkanReadback");
    while (true) {
        size_t index{};
        {
            std::unique_lock lock{headless_slot_mutex};
            if (!headless_slot_cv.wait(lock, stop_token,
                                       [this] { return !headless_readback_queue.empty(); })) {
                return;
            }
            index = headless_readback_queue.front();
            headless_readback_queue.pop_front();
        }

        HeadlessSlot& slot = headless_slots[index];
        scheduler.GetMasterSemaphore().Wait(slot.tick);
        slot.buffer.Invalidate();
        size_t previous{};
        {
            // The frontend reads the frame under this lock, so the slot it reads from is only
            // replaced between two of its reads
            std::scoped_lock lock{headless_frame_mutex};
            previous = headless_frame_slot;
            headless_frame_slot = index;
            headless_frame = std::as_const(slot.buffer).Mapped().first(slot.buffer_size);
            headless_width = slot.width;
            headless_height = slot.height;
            render_window.OnFrameDisplayed();
        }

        if (previous < headless_slots.size()) {
            {
                std::scoped_lock lock{headless_slot_mutex};
                headless_slots[previous].busy = false;
            }
            headless_slot_cv.notify_all();
        }
    }
}

void RendererVulkan::Report() const {
    using namespace Common::Literals;
    const std::string vendor_name{device.GetVendorName()};
    const std::string model_name{device.GetModelName()};
    const std::string driver_version = GetDriverVersion(device);
    const std::string driver_name = fmt::format("{} {}", vendor_name, driver_version);

    const std::string api_version = GetReadableVersion(device.ApiVersion());

    const std::string extensions = BuildCommaSeparatedExtensions(device.GetAvailableExtensions());

    const auto available_vram = static_cast<f64>(device.GetDeviceLocalMemory()) / f64{1_GiB};

    LOG_INFO(Render_Vulkan, "Driver: {}", driver_name);
    LOG_INFO(Render_Vulkan, "Device: {}", model_name);
    LOG_INFO(Render_Vulkan, "Vulkan: {}", api_version);
    LOG_INFO(Render_Vulkan, "Available VRAM: {:.2f} GiB", available_vram);
}

vk::Buffer RendererVulkan::RenderToBuffer(std::span<const Tegra::FramebufferConfig> framebuffers,
                                          const Layout::FramebufferLayout& layout, VkFormat format,
                                          VkDeviceSize buffer_size) {
    auto frame = [&]() {
        Frame f{};
        f.image =
            CreateWrappedImage(memory_allocator, VkExtent2D{layout.width, layout.height}, format);
        f.image_view = CreateWrappedImageView(device, f.image, format);
        f.framebuffer = blit_capture.CreateFramebuffer(device, layout, *f.image_view, format);
        return f;
    }();

    auto dst_buffer = CreateWrappedBuffer(memory_allocator, buffer_size, MemoryUsage::Download);
    blit_capture.DrawToFrame(device, rasterizer, &frame, framebuffers, layout, 1, format);

    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([&](vk::CommandBuffer cmdbuf) {
        DownloadColorImage(cmdbuf, *frame.image, *dst_buffer,
                           VkExtent3D{layout.width, layout.height, 1});
    });

    // Ensure the copy is fully completed before saving the capture
    scheduler.Finish();

    // Copy backing image data to the capture buffer
    dst_buffer.Invalidate();
    return dst_buffer;
}

void RendererVulkan::PresentExternal(std::span<const Tegra::FramebufferConfig> framebuffers) {
    if (framebuffers.empty()) {
        return;
    }
    // More slots than the frontend holds (External::PickSlot), so a free one is always there
    constexpr u32 SlotCount = 5;
    constexpr VkFormat format = VK_FORMAT_B8G8R8A8_UNORM;
    if (external_frames.size() != SlotCount) {
        external_frames.resize(SlotCount);
    }
    const Layout::FramebufferLayout layout{render_window.GetFramebufferLayout()};
    headless_width = layout.width;
    headless_height = layout.height;

    const u32 slot = External::PickSlot(SlotCount);
    Frame& frame = external_frames[slot];

    // The frontend sampled this image in an earlier frame on the same queue: its reads
    // finish before the image is drawn into again. Its old contents are not kept.
    scheduler.RequestOutsideRenderPassOperationContext();
    if (frame.image) {
        scheduler.Record([image = *frame.image](vk::CommandBuffer cmdbuf) {
            const VkImageMemoryBarrier barrier{
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .pNext = nullptr,
                .srcAccessMask = 0,
                .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = image,
                .subresourceRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
            };
            cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                   VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, barrier);
        });
    }

    // Makes the slot's image on first use and when the size changes (PresentManager::RecreateFrame)
    blit_swapchain.DrawToFrame(device, rasterizer, &frame, framebuffers, layout, SlotCount,
                               format);

    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([image = *frame.image](vk::CommandBuffer cmdbuf) {
        const VkImageMemoryBarrier barrier{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .pNext = nullptr,
            .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
            .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image,
            .subresourceRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
        };
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                               VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, barrier);
    });
    // Submitted, not waited for: the frontend's work on the same queue comes after it
    scheduler.Flush();

    External::Publish(External::Frame{
        .image = *frame.image,
        .view = *frame.image_view,
        .format = format,
        .width = frame.width,
        .height = frame.height,
        .slot = slot,
    });
}

void RendererVulkan::RenderScreenshot(std::span<const Tegra::FramebufferConfig> framebuffers) {
    if (!renderer_settings.screenshot_requested) {
        return;
    }

    const auto& layout{renderer_settings.screenshot_framebuffer_layout};
    const auto dst_buffer = RenderToBuffer(framebuffers, layout, VK_FORMAT_B8G8R8A8_UNORM,
                                           layout.width * layout.height * 4);

    std::memcpy(renderer_settings.screenshot_bits, dst_buffer.Mapped().data(),
                dst_buffer.Mapped().size());
    renderer_settings.screenshot_complete_callback(false);
    renderer_settings.screenshot_requested = false;
}

std::vector<u8> RendererVulkan::GetAppletCaptureBuffer() {
    using namespace VideoCore::Capture;

    std::vector<u8> out(VideoCore::Capture::TiledSize);

    if (!applet_frame.image) {
        return out;
    }

    const auto dst_buffer =
        CreateWrappedBuffer(memory_allocator, VideoCore::Capture::TiledSize, MemoryUsage::Download);

    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([&](vk::CommandBuffer cmdbuf) {
        DownloadColorImage(cmdbuf, *applet_frame.image, *dst_buffer, CaptureImageExtent);
    });

    // Ensure the copy is fully completed before writing the capture
    scheduler.Finish();

    // Swizzle image data to the capture buffer
    dst_buffer.Invalidate();
    Tegra::Texture::SwizzleTexture(out, dst_buffer.Mapped(), BytesPerPixel, LinearWidth,
                                   LinearHeight, LinearDepth, BlockHeight, BlockDepth);

    return out;
}

void RendererVulkan::RenderAppletCaptureLayer(
    std::span<const Tegra::FramebufferConfig> framebuffers) {
    if (!applet_frame.image) {
        applet_frame.image = CreateWrappedImage(memory_allocator, CaptureImageSize, CaptureFormat);
        applet_frame.image_view = CreateWrappedImageView(device, applet_frame.image, CaptureFormat);
        applet_frame.framebuffer = blit_applet.CreateFramebuffer(device,
            VideoCore::Capture::Layout, *applet_frame.image_view, CaptureFormat);
    }

    scheduler.RequestOutsideRenderPassOperationContext();
    blit_applet.DrawToFrame(device, rasterizer, &applet_frame, framebuffers, VideoCore::Capture::Layout, 1,
                            CaptureFormat);
}

} // namespace Vulkan
