// Copyright 2023-2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#include <cstdlib>
#include <optional>
#include <string_view>
#include "common/checked.h"
#include "common/hitch_tracker.h"
#include "common/microprofile.h"
#include "common/settings.h"
#include "common/thread.h"
#include "common/trace_markers.h"
#include "core/frontend/desktop_presentation.h"
#include "core/frontend/dual_refresh.h"
#include "core/frontend/emu_window.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_present_window.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_swapchain.h"
#include "video_core/renderer_vulkan/vk_turnip_output.h"
#ifdef RF_WAYLAND_OUTPUT
#include "video_core/renderer_vulkan/wayland_hud.h"
#endif
#include "vk_platform.h"

#include <vk_mem_alloc.h>

MICROPROFILE_DEFINE(Vulkan_WaitPresent, "Vulkan", "Wait For Present", MP_RGB(128, 128, 128));

namespace Vulkan {

namespace {

bool DirectSurface(Frontend::WindowSystemType type) {
#ifdef RF_WAYLAND_OUTPUT
    if (type == Frontend::WindowSystemType::Wayland) {
        return true;
    }
#endif
    return type == Frontend::WindowSystemType::X11;
}

bool UseSecondarySpare(Frontend::EmuWindow& window) {
#if defined(__linux__) && defined(ENABLE_QT) && !defined(__ANDROID__) && !defined(HAVE_LIBRETRO)
    const auto* flag = std::getenv("AZAHAR_VK_X11_AUX_SPARE");
    return flag && std::string_view{flag} == "1" && window.isSecondary() &&
           DirectSurface(window.GetWindowInfo().type) &&
           Settings::values.async_presentation.GetValue();
#else
    return false;
#endif
}

bool CanBlitToSwapchain(const vk::PhysicalDevice& physical_device, vk::Format format) {
    const vk::FormatProperties props{physical_device.getFormatProperties(format)};
    return static_cast<bool>(props.optimalTilingFeatures & vk::FormatFeatureFlagBits::eBlitDst);
}

[[nodiscard]] vk::ImageSubresourceLayers MakeImageSubresourceLayers() {
    return vk::ImageSubresourceLayers{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .mipLevel = 0,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
}

[[nodiscard]] vk::ImageBlit MakeImageBlit(s32 frame_width, s32 frame_height, s32 swapchain_width,
                                          s32 swapchain_height) {
    return vk::ImageBlit{
        .srcSubresource = MakeImageSubresourceLayers(),
        .srcOffsets =
            std::array{
                vk::Offset3D{
                    .x = 0,
                    .y = 0,
                    .z = 0,
                },
                vk::Offset3D{
                    .x = frame_width,
                    .y = frame_height,
                    .z = 1,
                },
            },
        .dstSubresource = MakeImageSubresourceLayers(),
        .dstOffsets =
            std::array{
                vk::Offset3D{
                    .x = 0,
                    .y = 0,
                    .z = 0,
                },
                vk::Offset3D{
                    .x = swapchain_width,
                    .y = swapchain_height,
                    .z = 1,
                },
            },
    };
}

[[nodiscard]] vk::ImageCopy MakeImageCopy(u32 frame_width, u32 frame_height, u32 swapchain_width,
                                          u32 swapchain_height) {
    return vk::ImageCopy{
        .srcSubresource = MakeImageSubresourceLayers(),
        .srcOffset =
            vk::Offset3D{
                .x = 0,
                .y = 0,
                .z = 0,
            },
        .dstSubresource = MakeImageSubresourceLayers(),
        .dstOffset =
            vk::Offset3D{
                .x = 0,
                .y = 0,
                .z = 0,
            },
        .extent =
            vk::Extent3D{
                .width = std::min(frame_width, swapchain_width),
                .height = std::min(frame_height, swapchain_height),
                .depth = 1,
            },
    };
}

} // Anonymous namespace

PresentWindow::PresentWindow(Frontend::EmuWindow& emu_window_, const Instance& instance_,
                             Scheduler& scheduler_, bool low_refresh_rate_,
                             std::optional<vk::Format> direct_main_format)
    : emu_window{emu_window_}, instance{instance_}, scheduler{scheduler_},
      low_refresh_rate{low_refresh_rate_},
      surface{CreateSurface(instance.GetInstance(), emu_window)}, next_surface{surface},
      swapchain{instance, emu_window.GetFramebufferLayout().width,
                emu_window.GetFramebufferLayout().height, surface, low_refresh_rate_,
                UseSecondarySpare(emu_window), Frontend::WantsWaylandDirect(emu_window)},
      // The two windows share pipelines. When their formats differ, draw into an
      // offscreen image of the main format and blit it to the secondary surface.
      offscreen_format{direct_main_format.value_or(swapchain.GetSurfaceFormat().format)},
      graphics_queue{instance.GetGraphicsQueue()},
      present_renderpass{CreateRenderpass(vk::AttachmentLoadOp::eClear,
                                          vk::ImageLayout::eTransferSrcOptimal)},
      present_renderpass_uncleared{CreateRenderpass(vk::AttachmentLoadOp::eDontCare,
                                                    vk::ImageLayout::eTransferSrcOptimal)},
      direct_renderpass{
          CreateRenderpass(vk::AttachmentLoadOp::eClear, vk::ImageLayout::ePresentSrcKHR)},
      direct_renderpass_uncleared{
          CreateRenderpass(vk::AttachmentLoadOp::eDontCare, vk::ImageLayout::ePresentSrcKHR)},
      vsync_enabled{Settings::values.use_vsync.GetValue()},
      blit_supported{
          CanBlitToSwapchain(instance.GetPhysicalDevice(), swapchain.GetSurfaceFormat().format)},
      use_present_thread{Settings::values.async_presentation.GetValue() ||
                         emu_window.GetWindowInfo().type == Frontend::WindowSystemType::Drm},
      is_main_window{!emu_window.isSecondary()},
      drop_stale_frames{emu_window.GetWindowInfo().type == Frontend::WindowSystemType::Drm},
      last_render_surface{emu_window.GetWindowInfo().render_surface}, copy_meter{instance},
      drm_refresh_in_use{emu_window.GetWindowInfo().drm_mode_refresh} {
#ifdef RF_WAYLAND_OUTPUT
    if (is_main_window &&
        emu_window.GetWindowInfo().type == Frontend::WindowSystemType::Wayland) {
        hud = Frontend::WaylandHud::Create(emu_window.GetWindowInfo().display_connection);
    }
#endif
#ifdef ANDROID
    draws_into_swapchain = use_present_thread;
#endif
    if (const auto request = Frontend::DesktopOutput().direct) {
        if (!*request) {
            desktop_present_reason = "disabled";
        } else if (!is_main_window && !Frontend::DesktopOutput().both) {
            desktop_present_reason = "secondary";
        } else if (!DirectSurface(emu_window.GetWindowInfo().type)) {
            desktop_present_reason = "unsupported-window-system";
        } else if (!use_present_thread) {
            desktop_present_reason = "sync";
        } else if (!is_main_window && !direct_main_format) {
            desktop_present_reason = "main-offscreen";
        } else if (!is_main_window && direct_main_format != GetSurfaceFormat()) {
            desktop_present_reason = "format";
        } else {
            const auto physical = instance.GetPhysicalDevice();
            try {
                const auto capabilities = physical.getSurfaceCapabilitiesKHR(surface);
                desktop_direct =
                    !swapchain.NeedsRecreation() &&
                    (capabilities.supportedUsageFlags & vk::ImageUsageFlagBits::eColorAttachment) &&
                    physical.getSurfaceSupportKHR(instance.GetPresentQueueFamilyIndex(), surface);
            } catch (const vk::SurfaceLostKHRError&) {
                desktop_direct = false;
            }
            desktop_present_reason = desktop_direct ? "enabled" : "surface";
            draws_into_swapchain = desktop_direct;
        }
    }
    LogDesktopPresentPath();
    UpdateDisplay();
    if (draws_into_swapchain) {
        MakeImageFrames();
        present_thread =
            std::jthread([this](std::stop_token token) { DirectPresentThread(token); });
        return;
    }

    // Frames are copied into the swapchain, so the pool can be larger than it.
    // With stale frames dropped, two spare frames keep emulation from waiting
    // on the panel unless it runs over twice the panel's refresh rate.
    const u32 num_images = swapchain.OffscreenFrameCount() + (drop_stale_frames ? 2 : 0);
    const vk::Device device = instance.GetDevice();

    const vk::CommandPoolCreateInfo pool_info = {
        .flags = vk::CommandPoolCreateFlagBits::eResetCommandBuffer |
                 vk::CommandPoolCreateFlagBits::eTransient,
        .queueFamilyIndex = instance.GetGraphicsQueueFamilyIndex(),
    };
    command_pool = device.createCommandPool(pool_info);

    const vk::CommandBufferAllocateInfo alloc_info = {
        .commandPool = command_pool,
        .level = vk::CommandBufferLevel::ePrimary,
        .commandBufferCount = num_images,
    };
    const std::vector command_buffers = device.allocateCommandBuffers(alloc_info);

    if (UseSecondarySpare(emu_window)) {
        LOG_INFO(Render_Vulkan, "AUX_OFFSCREEN allocated={}", num_images);
    }
    swap_chain.resize(num_images);
    for (u32 i = 0; i < num_images; i++) {
        Frame& frame = swap_chain[i];
        frame.cmdbuf = command_buffers[i];
        frame.render_ready = device.createSemaphore({});
        frame.present_done = device.createFence({.flags = vk::FenceCreateFlagBits::eSignaled});
        free_queue.push(&frame);
    }

    if (instance.HasDebuggingToolAttached()) {
        for (u32 i = 0; i < num_images; ++i) {
            SetObjectName(device, swap_chain[i].cmdbuf, "Swapchain Command Buffer {}", i);
            SetObjectName(device, swap_chain[i].render_ready,
                          "Swapchain Semaphore: render_ready {}", i);
            SetObjectName(device, swap_chain[i].present_done, "Swapchain Fence: present_done {}",
                          i);
        }
    }

    if (use_present_thread) {
        present_thread = std::jthread([this](std::stop_token token) { PresentThread(token); });
    }
}

void PresentWindow::BeginShutdown() {
    {
        std::scoped_lock lock{queue_mutex};
        // The renderer still has a live worker. Let it bind frames already in flight
        // unless the presenter cannot obtain another image.
        if (desktop_direct && late_unbound != 0) {
            drain_late_binds = true;
            return;
        }
        closing = true;
        if (desktop_direct) {
            wants_images = false;
        }
    }
    free_cv.notify_all();
    frame_cv.notify_all();
}

void PresentWindow::FinishShutdown() {
    if (!present_thread.joinable()) {
        return;
    }
    WaitPresent();
    present_thread.request_stop();
    frame_cv.notify_all();
    present_thread.join();
}

PresentWindow::~PresentWindow() {
    const vk::Device device = instance.GetDevice();
    BeginShutdown();
#if defined(__linux__) && defined(ENABLE_QT) && !defined(__ANDROID__) && !defined(HAVE_LIBRETRO)
    // Normally already joined by RendererVulkan. Also handle unwinding its constructor.
    // The main window outlives the scheduler callbacks, so never submit from here.
    FinishShutdown();
#else
    scheduler.Finish();
    if (draws_into_swapchain) {
        // It may be after an image, or wait for a surface that does not come any more
        present_thread.request_stop();
        present_thread.join();
        std::scoped_lock lock{scheduler.submit_mutex, scheduler.present_mutex};
        device.waitIdle();
    }
#endif
    if (draws_into_swapchain) {
        DestroyImageFrames();
    }
    // If the window is destroyed before the next_surface is
    // consumed, make sure to destroy it here to prevent a
    // resource leak.
    if (next_surface && next_surface != surface) {
        instance.GetInstance().destroySurfaceKHR(next_surface);
        next_surface = vk::SurfaceKHR{};
    }
    if constexpr (Frontend::DualRefresh::Required) {
        Frontend::dual_refresh.Window(!is_main_window).Invalidate();
    }
    device.destroyRenderPass(present_renderpass);
    device.destroyRenderPass(present_renderpass_uncleared);
    device.destroyRenderPass(direct_renderpass);
    device.destroyRenderPass(direct_renderpass_uncleared);
    device.destroyRenderPass(overlay_pass);
    if (draws_into_swapchain) {
        return;
    }
    device.destroyCommandPool(command_pool);
    for (auto& frame : swap_chain) {
        device.destroyImageView(frame.image_view);
        device.destroyFramebuffer(frame.framebuffer);
        device.destroySemaphore(frame.render_ready);
        device.destroyFence(frame.present_done);
        vmaDestroyImage(instance.GetAllocator(), frame.image, frame.allocation);
    }
}

void PresentWindow::RecreateFrame(Frame* frame, u32 width, u32 height) {
    vk::Device device = instance.GetDevice();
    if (frame->framebuffer) {
        device.destroyFramebuffer(frame->framebuffer);
    }
    if (frame->image_view) {
        device.destroyImageView(frame->image_view);
    }
    if (frame->image) {
        vmaDestroyImage(instance.GetAllocator(), frame->image, frame->allocation);
    }

    const vk::Format format = offscreen_format;
    const vk::ImageCreateInfo image_info = {
        .imageType = vk::ImageType::e2D,
        .format = format,
        .extent = {width, height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .usage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferSrc,
    };

    const VmaAllocationCreateInfo alloc_info = {
        .flags = VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
        .requiredFlags = 0,
        .preferredFlags = 0,
        .pool = VK_NULL_HANDLE,
        .pUserData = nullptr,
    };

    VkImage unsafe_image{};
    VkImageCreateInfo unsafe_image_info = static_cast<VkImageCreateInfo>(image_info);

    VkResult result = vmaCreateImage(instance.GetAllocator(), &unsafe_image_info, &alloc_info,
                                     &unsafe_image, &frame->allocation, nullptr);
    if (result != VK_SUCCESS) [[unlikely]] {
        LOG_CRITICAL(Render_Vulkan, "Failed allocating texture with error {}", result);
        UNREACHABLE();
    }
    frame->image = vk::Image{unsafe_image};

    const vk::ImageViewCreateInfo view_info = {
        .image = frame->image,
        .viewType = vk::ImageViewType::e2D,
        .format = format,
        .subresourceRange{
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = 1,
        },
    };
    frame->image_view = device.createImageView(view_info);

    const vk::FramebufferCreateInfo framebuffer_info = {
        .renderPass = present_renderpass,
        .attachmentCount = 1,
        .pAttachments = &frame->image_view,
        .width = width,
        .height = height,
        .layers = 1,
    };
    frame->framebuffer = instance.GetDevice().createFramebuffer(framebuffer_info);
    frame->renderpass = present_renderpass;
    frame->renderpass_uncleared = present_renderpass_uncleared;

    frame->width = width;
    frame->height = height;
}

void PresentWindow::MakeImageFrames() {
    const vk::Device device = instance.GetDevice();
    const vk::Format format = swapchain.GetSurfaceFormat().format;
    const vk::Extent2D extent = swapchain.GetExtent();
    const auto images = swapchain.Images();
    const bool can_blit = instance.SupportsRotatedOutput() && draws_into_swapchain &&
                          TurnipOutput::SupportsSurface(emu_window.GetWindowInfo().type) &&
                          blit_supported && swapchain.SupportsOpaqueBlit();
    if (can_blit && !overlay_pass) {
        overlay_pass =
            CreateRenderpass(vk::AttachmentLoadOp::eLoad, vk::ImageLayout::ePresentSrcKHR);
    }
    swap_chain.assign(images.size(), Frame{});
    for (u32 i = 0; i < images.size(); i++) {
        Frame& frame = swap_chain[i];
        frame.width = extent.width;
        frame.height = extent.height;
        frame.image = images[i];
        frame.image_index = i;
        frame.rotation = swapchain.GetPreRotation();
        frame.explicit_acquire = desktop_direct;
        frame.overlay_pass = can_blit ? overlay_pass : vk::RenderPass{};
        frame.renderpass = direct_renderpass;
        frame.renderpass_uncleared = direct_renderpass_uncleared;
        frame.render_ready = device.createSemaphore({});
        const vk::ImageViewCreateInfo view_info = {
            .image = frame.image,
            .viewType = vk::ImageViewType::e2D,
            .format = format,
            .subresourceRange{
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = 1,
            },
        };
        frame.image_view = device.createImageView(view_info);
        const vk::FramebufferCreateInfo framebuffer_info = {
            .renderPass = direct_renderpass,
            .attachmentCount = 1,
            .pAttachments = &frame.image_view,
            .width = extent.width,
            .height = extent.height,
            .layers = 1,
        };
        frame.framebuffer = device.createFramebuffer(framebuffer_info);
    }
    // One more than images: the one whose turn it is was then waited for long ago
    acquire_semaphores.resize(images.size() + 1);
    for (vk::Semaphore& semaphore : acquire_semaphores) {
        semaphore = device.createSemaphore({});
    }
    acquire_ticks.assign(acquire_semaphores.size(), 0);
    next_acquire_slot = 0;
    {
        // (A frame that stands for one of the images there were does not get one of these)
        std::scoped_lock lock{queue_mutex};
        image_generation++;
        if (!swap_chain.empty()) {
            const Frame& like = swap_chain.front();
            image_shape = ImageShape{
                .width = like.width,
                .height = like.height,
                .rotation = like.rotation,
                .renderpass = like.renderpass,
                .renderpass_uncleared = like.renderpass_uncleared,
                .valid = true,
            };
        }
    }
}

void PresentWindow::DestroyImageFrames() {
    {
        // (No stand-in is made for images that are going away)
        std::scoped_lock lock{queue_mutex};
        image_shape.valid = false;
    }
    const vk::Device device = instance.GetDevice();
    for (Frame& frame : swap_chain) {
        device.destroyFramebuffer(frame.framebuffer);
        device.destroyImageView(frame.image_view);
        device.destroySemaphore(frame.render_ready);
    }
    swap_chain.clear();
    for (const vk::Semaphore semaphore : acquire_semaphores) {
        device.destroySemaphore(semaphore);
    }
    acquire_semaphores.clear();
}

Frame* PresentWindow::GetRenderFrame() {
    MICROPROFILE_SCOPE(Vulkan_WaitPresent);
    // Blocks when all presentation frames are queued or still being presented.
    CITRA_TRACE_SCOPE("Vulkan::WaitPresentFrame");
    CITRA_HITCH_SCOPE(PresentQueue);

    if (draws_into_swapchain) {
        std::unique_lock lock{queue_mutex};
        // The first desktop request and a new layout must start with an acquired image.
        bool allow_late = !desktop_direct || wants_images;
        if (desktop_direct) {
            // Do not give a new layout an old image, or enqueue more late binds behind a
            // pending resize. Only the presenter touches the live swapchain.
            if (desktop_reconfigure) {
                free_cv.wait(lock, [this] { return !desktop_reconfigure || closing; });
            }
            if (closing) {
                return nullptr;
            }
            const auto& layout = emu_window.GetFramebufferLayout();
            const vk::Extent2D extent{layout.width, layout.height};
            const u32 rotation = emu_window.GetOutputRotation(extent.width, extent.height);
            const bool sideways = image_shape.rotation == 90 || image_shape.rotation == 270;
            const vk::Extent2D active = sideways
                ? vk::Extent2D{image_shape.height, image_shape.width}
                : vk::Extent2D{image_shape.width, image_shape.height};
            const bool resized = rotation != requested_rotation ||
                                 (extent != requested_extent && extent != active);
            requested_extent = extent;
            requested_rotation = rotation;
            if (resized || vsync_enabled != Settings::values.use_vsync.GetValue()) {
                allow_late = false;
                desktop_reconfigure = true;
                wants_images = true;
                frame_cv.notify_all();
                free_cv.wait(lock, [this] { return !desktop_reconfigure || closing; });
                if (closing) {
                    return nullptr;
                }
            }
        }
        const u32 experiments = Common::TraceMarkers::Experiments4();
        const bool late = allow_late && !surface_lost && image_shape.valid &&
                          (free_queue.empty() || late_unbound != 0 ||
                           (experiments & Common::TraceMarkers::AlwaysLateImage) != 0);
        if (late) {
            if (!wants_images) {
                wants_images = true;
                frame_cv.notify_all();
            }
            // (All of them under way: the render thread is that far behind. Waited for.)
            free_cv.wait(lock, [this] {
                return (!late_in_use[next_late_frame] && !desktop_reconfigure) || closing;
            });
            if (late_in_use[next_late_frame] || (desktop_direct && closing)) {
                // (The window is going away, and this place is still the render thread's: no
                // frame is drawn any more)
                return nullptr;
            }
            const u32 slot = next_late_frame;
            next_late_frame = (next_late_frame + 1) % LATE_FRAMES;
            late_in_use[slot] = true;
            late_unbound++;
            const ImageShape& like = image_shape;
            Frame* frame = &late_frames[slot];
            *frame = Frame{};
            frame->width = like.width;
            frame->height = like.height;
            frame->rotation = like.rotation;
            frame->renderpass = like.renderpass;
            frame->renderpass_uncleared = like.renderpass_uncleared;
            frame->late = true;
            frame->generation = image_generation;
            lock.unlock();
            scheduler.Record([this, frame](vk::CommandBuffer) { BindLate(frame); });
            return frame;
        }
        if (!wants_images || free_queue.empty()) {
            wants_images = true;
            waits_for_image = free_queue.empty();
            frame_cv.notify_all();
        }
        free_cv.wait(lock, [this] {
            return (!free_queue.empty() && !desktop_reconfigure) || surface_lost ||
                   (desktop_direct && closing);
        });
        waits_for_image = false;
        if (free_queue.empty() || (desktop_direct && closing)) {
            return nullptr;
        }
        Frame* frame = free_queue.front();
        free_queue.pop();
        images_drawn_into++;
        return frame;
    }

    // Wait for free presentation frames
    std::unique_lock lock{free_mutex};
    free_cv.wait(lock, [this] { return !free_queue.empty(); });

    // Take the frame from the queue
    Frame* frame = free_queue.front();
    free_queue.pop();

    vk::Device device = instance.GetDevice();
    vk::Result result{};

    const auto wait = [&]() {
        result = device.waitForFences(frame->present_done, false, std::numeric_limits<u64>::max());
        return result;
    };

    // Wait for the presentation to be finished so all frame resources are free
    while (wait() != vk::Result::eSuccess) {
        // Retry if the waiting times out
        if (result == vk::Result::eTimeout) {
            continue;
        }

        // eErrorInitializationFailed occurs on Mali GPU drivers due to them
        // using the ppoll() syscall which isn't correctly restarted after a signal,
        // we need to manually retry waiting in that case
        if (result == vk::Result::eErrorInitializationFailed) {
            continue;
        }
    }

    device.resetFences(frame->present_done);
    return frame;
}

void PresentWindow::BindLate(Frame* frame) {
    CITRA_TRACE_SCOPE("Vulkan::WaitDisplayImage");
    const auto start = std::chrono::steady_clock::now();
    Frame* image = nullptr;
    {
        std::unique_lock lock{queue_mutex};
        if (free_queue.empty()) {
            waits_for_image = true;
            frame_cv.notify_all();
            late_waits = true;
            UpdateImageWait();
        }
        free_cv.wait(lock, [this] { return !free_queue.empty() || surface_lost || closing; });
        if (late_waits) {
            late_waits = false;
            UpdateImageWait();
        }
        waits_for_image = false;
        late_unbound--;
        // A forced desktop rebuild can race an outstanding placeholder. No image has been
        // bound yet. PrepareDraw will use the replacement image's actual extent.
        if (!free_queue.empty() && !surface_lost && !closing &&
            (frame->generation == image_generation ||
             (desktop_direct && frame->rotation == image_shape.rotation))) {
            image = free_queue.front();
            free_queue.pop();
            images_drawn_into++;
        }
    }
    if (!image) {
        return;
    }
    frame->framebuffer = image->framebuffer;
    frame->image = image->image;
    frame->image_view = image->image_view;
    frame->render_ready = image->render_ready;
    frame->image_index = image->image_index;
    frame->image_acquired = image->image_acquired;
    frame->acquire_slot = image->acquire_slot;
    frame->explicit_acquire = image->explicit_acquire;
    frame->bound = image;
    late_count.fetch_add(1, std::memory_order_relaxed);
    late_wait_ns.fetch_add(static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                std::chrono::steady_clock::now() - start)
                                                .count()),
                           std::memory_order_relaxed);
}

void PresentWindow::UpdateImageWait() {
    if (!is_main_window) {
        return;
    }
    // A frame that waits for its image while the GPU is free for one waits for the display, which
    // has none free when the images it has are queued ahead of their times. The pacer is told:
    // that wait is not what a frame takes to be rendered, and asking for more lead on its
    // account would queue the images further ahead still.
    const auto now = std::chrono::steady_clock::now();
    if (late_waits && display_has_none) {
        pacer.BeginImageWait(now);
    } else {
        pacer.EndImageWait(now);
    }
}

void PresentWindow::CheckRefreshRequest() {
    if constexpr (!Frontend::DualRefresh::Required) {
        return;
    }
    auto& output = Frontend::dual_refresh.Window(!is_main_window);
    if (swapchain.NeedsRecreation()) {
        output.Invalidate();
        return;
    }
    const u64 request = Frontend::dual_refresh.Requested();
    if (request == last_refresh_request) {
        return;
    }
    last_refresh_request = request;
    // FIFO is the only supported mode that preserves the entire sequence.
    // A leased panel may discard queued frames even with FIFO.
    const bool ordered = swapchain.IsFifo() && !drop_stale_frames;
    output.Update(swapchain.QueryRefreshPeriod(), ordered, request);
}

void PresentWindow::UpdateDisplay() {
    if constexpr (Frontend::DualRefresh::Required) {
        const bool ordered =
            !swapchain.NeedsRecreation() && swapchain.IsFifo() && !drop_stale_frames;
        auto& output = Frontend::dual_refresh.Window(!is_main_window);
        output.Update(swapchain.GetRefreshPeriod(), ordered);
    }
    pre_rotation.store(swapchain.GetPreRotation(), std::memory_order_relaxed);
    if (!is_main_window) {
        return;
    }
    const bool timed = instance.IsDisplayTimingSupported();
    // A time for each image only works out when every image is shown, in order
    const bool paced = timed && swapchain.IsFifo();
    pacer.SetDisplay(swapchain.GetRefreshPeriod(), paced);
    can_pace = paced;
    Common::Hitches::SetDisplayTiming(timed, swapchain.GetRefreshPeriod(),
                                      swapchain.GetPresentModeName());
}

void PresentWindow::Present(Frame* frame, u64 vblank) {
    const auto now = std::chrono::steady_clock::now();
    frame->game_frame = Common::Hitches::CurrentGameFrame();
    frame->submitted = now;
    frame->present_id = 0;
    frame->desired_time = 0;
    if (is_main_window) {
        if (++next_present_id == 0) {
            next_present_id = 1;
        }
        frame->present_id = next_present_id;

        // At another speed than the normal one there is no pace to keep
        if (can_pace && Settings::GetFrameLimit() == 100.0) {
            frame->desired_time = pacer.Schedule(frame->present_id, vblank, now);
        } else {
            pacer.Reset();
        }
        if (Common::Hitches::IsEnabled()) {
            const VideoCore::FramePacer::Status status = pacer.GetStatus();
            Common::Hitches::SetPacing(Common::Hitches::Pacing{
                .active = status.active,
                .locked = status.locked,
                .overloaded = status.overloaded,
                .speed = status.speed,
                .lead_ms = status.lead_ms,
                .target_ms = status.target_ms,
                .work_ms = status.work_ms,
                .ready_ms = status.ready_ms,
                .slips = status.slips,
                .misses = status.misses,
            });
        }
    }

    if (draws_into_swapchain) {
        frame->tick = scheduler.CurrentTick() - 1;
    }
    if (!use_present_thread) {
        scheduler.WaitWorker();
        CopyToSwapchain(frame);
        free_queue.push(frame);
        return;
    }

    scheduler.Record([this, frame](vk::CommandBuffer) {
        Frame* shown = frame;
        if (frame->late) {
            // What is shown is the image it came to stand for, if it got one
            shown = frame->bound;
            if (shown) {
                shown->game_frame = frame->game_frame;
                shown->submitted = frame->submitted;
                shown->present_id = frame->present_id;
                shown->desired_time = frame->desired_time;
                shown->tick = frame->tick;
            }
        }
        std::unique_lock lock{queue_mutex};
        if (frame->late) {
            late_in_use[static_cast<std::size_t>(frame - late_frames.data())] = false;
            free_cv.notify_all();
            if (!shown) {
                return;
            }
        }
        present_queue.push(shown);
        if (draws_into_swapchain) {
            images_drawn_into--;
            frame_cv.notify_all();
        } else {
            frame_cv.notify_one();
        }
    });
    // On to the render thread now. Left in the batch that is being recorded, the frame would
    // be passed on only when the next frame's drawing sends that batch: 5 to 15 ms of delay
    // on the way to the screen for nothing.
    scheduler.DispatchWork();
}

void PresentWindow::WaitPresent() {
    if (!use_present_thread) {
        return;
    }
    if (draws_into_swapchain) {
        std::unique_lock lock{queue_mutex};
        frame_cv.wait(lock, [this] { return present_queue.empty() && !is_showing; });
        return;
    }

    // Wait for the present queue to be empty
    {
        std::unique_lock queue_lock{queue_mutex};
        frame_cv.wait(queue_lock, [this] { return present_queue.empty(); });
    }

    // The above condition will be satisfied when the last frame is taken from the queue.
    // To ensure that frame has been presented as well take hold of the swapchain
    // mutex.
    std::scoped_lock swapchain_lock{swapchain_mutex};
}

void PresentWindow::PresentThread(std::stop_token token) {
    Common::SetCurrentThreadName("VulkanPresent");
    Common::Checked::SetRole(Common::Checked::Role::Present);
    while (!token.stop_requested()) {
        std::unique_lock lock{queue_mutex};

        // Wait for presentation frames
        Common::CondvarWait(frame_cv, lock, token, [this] { return !present_queue.empty(); });
        if (token.stop_requested()) {
            return;
        }

        // Take the frame and notify anyone waiting
        Frame* frame = present_queue.front();
        present_queue.pop();
        while (drop_stale_frames && !present_queue.empty()) {
            // A newer frame is ready: skip this one rather than wait a vblank for it.
            DropFrame(frame);
            frame = present_queue.front();
            present_queue.pop();
        }
        frame_cv.notify_one();

        // By exchanging the lock ownership we take the swapchain lock
        // before the queue lock goes out of scope. This way the swapchain
        // lock in WaitPresent is guaranteed to occur after here.
        std::exchange(lock, std::unique_lock{swapchain_mutex});

        CopyToSwapchain(frame);

        // Free the frame for reuse
        std::scoped_lock fl{free_mutex};
        free_queue.push(frame);
        free_cv.notify_one();
    }
}

void PresentWindow::DropFrame(Frame* frame) {
    // Consume its render_ready signal and signal present_done as a present would.
    static constexpr vk::PipelineStageFlags wait_stage = vk::PipelineStageFlagBits::eAllCommands;
    const vk::SubmitInfo submit_info = {
        .waitSemaphoreCount = 1u,
        .pWaitSemaphores = &frame->render_ready,
        .pWaitDstStageMask = &wait_stage,
    };
    {
        std::scoped_lock submit_lock{scheduler.submit_mutex};
        try {
            graphics_queue.submit(submit_info, frame->present_done);
        } catch (vk::DeviceLostError& err) {
            LOG_CRITICAL(Render_Vulkan, "Device lost dropping a frame: {}", err.what());
            UNREACHABLE();
        }
    }
    std::scoped_lock fl{free_mutex};
    free_queue.push(frame);
    free_cv.notify_one();
}

bool PresentWindow::CancelStalledAcquire() {
    if (!desktop_direct) {
        return false;
    }
    // Qt may be joining the emulation thread before renderer teardown. Check only
    // after a failed wait, so a queued decoder frame can still draw on normal exit.
    std::scoped_lock lock{queue_mutex};
    if (!drain_late_binds && !emu_window.GetPresentationStopToken().stop_requested()) {
        return false;
    }
    closing = true;
    wants_images = false;
    free_cv.notify_all();
    return true;
}

void PresentWindow::DirectPresentThread(std::stop_token token) {
    Common::SetCurrentThreadName("VulkanPresent");
    Common::Checked::SetRole(Common::Checked::Role::Present);
    // While the display has none to spare it is asked again a little later, and not waited for: a frame
    // that gets ready meanwhile is to be shown at once. Held up here it would come to the display
    // together with the one after it, which then takes its place.
    static constexpr std::chrono::milliseconds SHORTEST_PAUSE{2};
    static constexpr std::chrono::milliseconds LONGEST_PAUSE{64};
    static constexpr std::chrono::milliseconds PATIENCE{20};
    std::chrono::milliseconds pause{0};
    while (!token.stop_requested()) {
        Frame* frame = nullptr;
        bool nothing_else_to_do = false;
        {
            std::unique_lock lock{queue_mutex};
            const auto has_frame = [this] { return !present_queue.empty(); };
            const auto wants_image = [this] {
                if (desktop_reconfigure && late_unbound == 0) {
                    return !closing && images_drawn_into == 0;
                }
                return wants_images && images_held < IMAGES_AHEAD;
            };
            if (pause.count() != 0 && !has_frame()) {
                frame_cv.wait_for(lock, pause, [&] {
                    return has_frame() || token.stop_requested() ||
                           ((waits_for_image || desktop_reconfigure) && images_drawn_into == 0);
                });
            } else {
                Common::CondvarWait(frame_cv, lock, token,
                                    [&] { return has_frame() || wants_image(); });
            }
            if (token.stop_requested()) {
                return;
            }
            if (has_frame()) {
                frame = present_queue.front();
                present_queue.pop();
                is_showing = true;
            } else if (!wants_image()) {
                pause = std::chrono::milliseconds{0};
                continue;
            }
            // (Whoever draws waits for an image, and there is no frame on its way here)
            nothing_else_to_do = waits_for_image && images_drawn_into == 0;
        }
        if (!frame) {
            const bool got_one =
                AcquireAhead(nothing_else_to_do ? PATIENCE : std::chrono::milliseconds{0}, token);
            pause = got_one ? std::chrono::milliseconds{0}
                            : std::clamp(pause * 2, SHORTEST_PAUSE, LONGEST_PAUSE);
            if (nothing_else_to_do) {
                pause = std::chrono::milliseconds{0};
            }
            continue;
        }
        pause = std::chrono::milliseconds{0};

        acquire_ticks[frame->acquire_slot] = frame->tick;
        if (desktop_direct || !swapchain.NeedsRecreation()) {
            Show(frame);
        }
        {
            std::scoped_lock lock{queue_mutex};
            is_showing = false;
            images_held--;
        }
        frame_cv.notify_all();
        if (IsOutdated()) {
            RemakeImages(false, token);
        }
    }
}

bool PresentWindow::IsOutdated() {
    if (desktop_direct) {
        std::scoped_lock lock{queue_mutex};
        // Keep acquiring for late binds and presenting in FIFO order until the old
        // generation has no consumer. Unused acquired images need no presentation.
        return desktop_reconfigure && !closing && late_unbound == 0 && images_drawn_into == 0 &&
               present_queue.empty();
    }
    return swapchain.IsOutputOutdated();
}

void PresentWindow::LogDesktopPresentPath() const {
    if (desktop_present_reason.empty()) {
        return;
    }
    const auto extent = swapchain.GetExtent();
    const bool wayland = emu_window.GetWindowInfo().type == Frontend::WindowSystemType::Wayland;
    LOG_INFO(Render_Vulkan, "{} window={} path={} reason={} extent={}x{} mode={}",
             wayland ? "VK_WAYLAND_PRESENT" : "VK_X11_PRESENT",
             is_main_window ? "main" : "secondary", draws_into_swapchain ? "direct" : "offscreen",
             desktop_present_reason, extent.width, extent.height, swapchain.GetPresentModeName());
}

bool PresentWindow::AcquireAhead(std::chrono::nanoseconds patience, std::stop_token token) {
    if (desktop_direct && IsOutdated() && !RemakeImages(false, token)) {
        return false;
    }
    MasterSemaphore* const gpu = scheduler.GetMasterSemaphore();
    // (What waits for an image meanwhile waits for the GPU first, and for the display from when
    // the GPU is free for one until the display gives one: see UpdateImageWait)
    const auto set_display_has_none = [this](bool none) {
        std::scoped_lock lock{queue_mutex};
        display_has_none = none;
        UpdateImageWait();
    };
    if (!gpu->IsFree(acquire_ticks[next_acquire_slot])) {
        set_display_has_none(false);
        if (patience.count() == 0) {
            return false;
        }
        gpu->Wait(acquire_ticks[next_acquire_slot]);
    }
    const vk::Semaphore semaphore = acquire_semaphores[next_acquire_slot];
    set_display_has_none(true);
    const std::optional<u32> image = swapchain.Acquire(semaphore, patience);
    set_display_has_none(!image && !swapchain.NeedsRecreation());
    if (!image) {
        if (patience.count() != 0 && CancelStalledAcquire()) {
            return false;
        }
        if (swapchain.NeedsRecreation()) {
            // X11 can return OUT_OF_DATE on the first acquire. Rebuild on the
            // same surface before reporting a lost surface to the waiting draw.
            RemakeImages(!desktop_direct, token);
        }
        return false;
    }
    Frame& frame = swap_chain[*image];
    frame.image_acquired = semaphore;
    frame.acquire_slot = next_acquire_slot;
    next_acquire_slot = (next_acquire_slot + 1) % static_cast<u32>(acquire_semaphores.size());
    {
        std::scoped_lock lock{queue_mutex};
        free_queue.push(&frame);
        images_held++;
    }
    // (All of them: the thread that decodes, waiting for an image or for a stand-in, and the
    // render thread waiting to bind one, wait on this with different conditions)
    free_cv.notify_all();
    return true;
}

bool PresentWindow::RemakeImages(bool new_surface, std::stop_token token) {
    if constexpr (Frontend::DualRefresh::Required) {
        Frontend::dual_refresh.Window(!is_main_window).Invalidate();
    }
    do {
        vk::Extent2D extent{};
        if (new_surface) {
            if (CancelStalledAcquire()) {
                return false;
            }
            {
                std::scoped_lock lock{queue_mutex};
                surface_lost = true;
            }
            free_cv.notify_all();
#ifdef ANDROID
            std::unique_lock lock{recreate_surface_mutex};
            Common::CondvarWait(recreate_surface_cv, lock, token,
                                [this] { return surface != next_surface; });
            if (token.stop_requested()) {
                return false;
            }
            surface = next_surface;
#endif
        }
        {
            std::unique_lock lock{queue_mutex};
            if (desktop_direct) {
                // An acquire failure can also trigger this path before a requested resize.
                // No new binds to the old chain once we start waiting for submit callbacks.
                desktop_reconfigure = true;
                free_queue = {};
            }
            Common::CondvarWait(frame_cv, lock, token,
                                [this] { return images_drawn_into == 0; });
            if (token.stop_requested() || (desktop_direct && closing)) {
                return false;
            }
            extent = requested_extent;
            swapchain.SetOutputRotation(requested_rotation);
            if (desktop_direct) {
                // An acquired image already submitted to the GPU still gets its one
                // presentation attempt. WSI may report OUT_OF_DATE for it as well.
                while (!present_queue.empty()) {
                    Frame* frame = present_queue.front();
                    present_queue.pop();
                    is_showing = true;
                    lock.unlock();
                    Show(frame);
                    lock.lock();
                    is_showing = false;
                }
            } else {
                free_queue = {};
                present_queue = {};
            }
            images_held = 0;
        }
        frame_cv.notify_all();
        {
            std::scoped_lock lock{scheduler.submit_mutex, scheduler.present_mutex};
            graphics_queue.waitIdle();
            if (instance.HasSeparatePresentQueue()) {
                instance.GetPresentQueue().waitIdle();
            }
            DestroyImageFrames();
            if (desktop_direct) {
                vsync_enabled = Settings::values.use_vsync.GetValue();
            } else {
                const auto& layout = emu_window.GetFramebufferLayout();
                extent = vk::Extent2D{layout.width, layout.height};
            }
            swapchain.Create(extent.width, extent.height, surface, low_refresh_rate);
            if (!swapchain.NeedsRecreation()) {
                MakeImageFrames();
                LogDesktopPresentPath();
            }
        }
        // (The surface may have gone again meanwhile)
        new_surface = true;
    } while (swapchain.NeedsRecreation());
    UpdateDisplay();
    {
        std::scoped_lock lock{queue_mutex};
        surface_lost = false;
        desktop_reconfigure = false;
    }
    free_cv.notify_all();
    return true;
}

void PresentWindow::Show(Frame* frame) {
    CITRA_TRACE_SCOPE("Vulkan::Show");
    {
        std::scoped_lock surface_lock{recreate_surface_mutex};
        Common::Hitches::NotePresentQueued(frame->present_id, frame->game_frame, frame->submitted,
                                           frame->desired_time);
        if (is_main_window) {
            pacer.NoteQueued(frame->present_id, std::chrono::steady_clock::now());
        }
        // Handing the image to the display blocks until the display has taken the one before it.
        // On a queue of its own that holds up nobody (see CopyToSwapchain).
        const bool own_queue = instance.HasSeparatePresentQueue();
        std::scoped_lock queue_lock{own_queue ? scheduler.present_mutex : scheduler.submit_mutex};
#ifdef RF_WAYLAND_OUTPUT
        if (hud)
            hud->BeforePresent(emu_window.GetWindowInfo().render_surface);
#endif
        swapchain.Present(frame->image_index, frame->render_ready, frame->present_id,
                          frame->desired_time);
    }
    CheckRefreshRequest();
    if (frame->present_id != 0) {
        std::scoped_lock surface_lock{recreate_surface_mutex};
        for (const vk::PastPresentationTimingGOOGLE& timing : swapchain.TakePresentTimings()) {
            pacer.NoteDisplayed(timing.presentID, timing.actualPresentTime,
                                static_cast<s64>(timing.presentMargin));
            Common::Hitches::NotePresentShown(timing.presentID, timing.actualPresentTime,
                                              timing.presentMargin);
        }
    }
}

void PresentWindow::NotifySurfaceChanged() {
#ifdef ANDROID
    std::scoped_lock lock{recreate_surface_mutex};

    // surfaceChanged() may notify us that a surface has changed
    // for the same surface multiple times. If that is the case
    // skip creating the surface again as that would cause a
    // vulkan ErrorNativeWindowInUseKHR.
    void* const render_surface = emu_window.GetWindowInfo().render_surface;
    if (render_surface == last_render_surface) {
        return;
    }
    last_render_surface = render_surface;

    // If an earlier notification produced a surface that CopyToSwapchain() has not consumed yet,
    // release it rather than just overwritting its handle and causing a leak.
    if (next_surface && next_surface != surface) {
        instance.GetInstance().destroySurfaceKHR(next_surface);
        next_surface = vk::SurfaceKHR{};
    }

    next_surface = CreateSurface(instance.GetInstance(), emu_window);
    recreate_surface_cv.notify_one();
#endif
}

void PresentWindow::CopyToSwapchain(Frame* frame) {
    CITRA_TRACE_SCOPE("Vulkan::CopyToSwapchain");
    const auto recreate_swapchain = [&]([[maybe_unused]] bool new_surface = true) {
        if constexpr (Frontend::DualRefresh::Required) {
            Frontend::dual_refresh.Window(!is_main_window).Invalidate();
        }
#ifdef ANDROID
        if (new_surface) {
            std::unique_lock lock{recreate_surface_mutex};
            recreate_surface_cv.wait(lock, [this]() { return surface != next_surface; });
            surface = next_surface;
        }
#endif
        std::scoped_lock submit_lock{scheduler.submit_mutex};
        graphics_queue.waitIdle();
        swapchain.Create(frame->width, frame->height, surface, low_refresh_rate);
        LogDesktopPresentPath();
        UpdateDisplay();
    };

#ifdef ANDROID
    if (swapchain.IsOutputOutdated()) [[unlikely]] {
        recreate_swapchain(false);
    }
#endif

#ifndef ANDROID
    // A leased panel follows the main screen's refresh: poll the window every
    // 30 frames, and make a new display surface when the wanted mode changes.
    if (drop_stale_frames && ++drm_poll_frames >= 30) {
        drm_poll_frames = 0;
        emu_window.PollEvents();
        const u32 wanted = emu_window.GetWindowInfo().drm_mode_refresh;
        if (wanted != drm_refresh_in_use) [[unlikely]] {
            drm_refresh_in_use = wanted;
            const vk::SurfaceKHR new_surface = [&] {
                std::scoped_lock submit_lock{scheduler.submit_mutex};
                graphics_queue.waitIdle();
                return CreateSurface(instance.GetInstance(), emu_window);
            }();
            if (new_surface) {
                surface = next_surface = new_surface;
                recreate_swapchain(false);
            }
        }
    }

    const bool use_vsync = Settings::values.use_vsync.GetValue();
    const bool size_changed =
        swapchain.GetWidth() != frame->width || swapchain.GetHeight() != frame->height;
    const bool vsync_changed = vsync_enabled != use_vsync;
    if (vsync_changed || size_changed) [[unlikely]] {
        vsync_enabled = use_vsync;
        recreate_swapchain();
    }
#endif

    // (Waits for the display to have an image free, see BindLate)
    if (is_main_window) {
        pacer.BeginImageWait(std::chrono::steady_clock::now());
    }
    while (!swapchain.AcquireNextImage()) {
#if defined(__linux__) && defined(ENABLE_QT) && !defined(__ANDROID__) && !defined(HAVE_LIBRETRO)
        {
            // The window may have gone away for good. Do not retry a lost surface forever
            // while FinishShutdown waits for the last offscreen copy.
            std::scoped_lock lock{queue_mutex};
            if (closing) {
                return;
            }
        }
#endif
        recreate_swapchain();
    }
    if (is_main_window) {
        pacer.EndImageWait(std::chrono::steady_clock::now());
    }

    const vk::Image swapchain_image = swapchain.Image();

    const vk::CommandBufferBeginInfo begin_info = {
        .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit,
    };
    const vk::CommandBuffer cmdbuf = frame->cmdbuf;
    cmdbuf.begin(begin_info);

    copy_meter.Begin(cmdbuf);
    const vk::Extent2D extent = swapchain.GetExtent();
    const std::array pre_barriers{
        vk::ImageMemoryBarrier{
            .srcAccessMask = vk::AccessFlagBits::eNone,
            .dstAccessMask = vk::AccessFlagBits::eTransferWrite,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eTransferDstOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = swapchain_image,
            .subresourceRange{
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = VK_REMAINING_ARRAY_LAYERS,
            },
        },
        vk::ImageMemoryBarrier{
            .srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
            .dstAccessMask = vk::AccessFlagBits::eTransferRead,
            .oldLayout = vk::ImageLayout::eTransferSrcOptimal,
            .newLayout = vk::ImageLayout::eTransferSrcOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = frame->image,
            .subresourceRange{
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = VK_REMAINING_ARRAY_LAYERS,
            },
        },
    };
    const vk::ImageMemoryBarrier post_barrier{
        .srcAccessMask = vk::AccessFlagBits::eTransferWrite,
        .dstAccessMask = vk::AccessFlagBits::eMemoryRead,
        .oldLayout = vk::ImageLayout::eTransferDstOptimal,
        .newLayout = vk::ImageLayout::ePresentSrcKHR,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = swapchain_image,
        .subresourceRange{
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = VK_REMAINING_ARRAY_LAYERS,
        },
    };

    cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eColorAttachmentOutput,
                           vk::PipelineStageFlagBits::eTransfer, vk::DependencyFlagBits::eByRegion,
                           {}, {}, pre_barriers);

    if (blit_supported) {
        cmdbuf.blitImage(frame->image, vk::ImageLayout::eTransferSrcOptimal, swapchain_image,
                         vk::ImageLayout::eTransferDstOptimal,
                         MakeImageBlit(frame->width, frame->height, extent.width, extent.height),
                         Settings::values.filter_mode.GetValue() ? vk::Filter::eLinear
                                                                 : vk::Filter::eNearest);
    } else {
        cmdbuf.copyImage(frame->image, vk::ImageLayout::eTransferSrcOptimal, swapchain_image,
                         vk::ImageLayout::eTransferDstOptimal,
                         MakeImageCopy(frame->width, frame->height, extent.width, extent.height));
    }

    cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
                           vk::PipelineStageFlagBits::eAllCommands,
                           vk::DependencyFlagBits::eByRegion, {}, {}, post_barrier);
    copy_meter.End(cmdbuf, 0);

    cmdbuf.end();

    static constexpr std::array<vk::PipelineStageFlags, 2> wait_stage_masks = {
        vk::PipelineStageFlagBits::eColorAttachmentOutput,
        vk::PipelineStageFlagBits::eAllGraphics,
    };

    const vk::Semaphore present_ready = swapchain.GetPresentReadySemaphore();
    const vk::Semaphore image_acquired = swapchain.GetImageAcquiredSemaphore();
    const std::array wait_semaphores = {image_acquired, frame->render_ready};

    vk::SubmitInfo submit_info = {
        .waitSemaphoreCount = static_cast<u32>(wait_semaphores.size()),
        .pWaitSemaphores = wait_semaphores.data(),
        .pWaitDstStageMask = wait_stage_masks.data(),
        .commandBufferCount = 1u,
        .pCommandBuffers = &cmdbuf,
        .signalSemaphoreCount = 1,
        .pSignalSemaphores = &present_ready,
    };

    // Handing the image to the display blocks until the display has taken the one before it,
    // which with a busy GPU is most of the time. On a queue of its own that holds up nobody:
    // the render thread goes on submitting the next frame meanwhile.
    const bool own_queue = instance.HasSeparatePresentQueue();
    {
        std::unique_lock submit_lock{scheduler.submit_mutex, std::defer_lock};
        std::unique_lock surface_lock{recreate_surface_mutex, std::defer_lock};
        std::lock(submit_lock, surface_lock);

        try {
            graphics_queue.submit(submit_info, frame->present_done);
        } catch (vk::DeviceLostError& err) {
            LOG_CRITICAL(Render_Vulkan, "Device lost during present submit: {}", err.what());
            UNREACHABLE();
        }

        Common::Hitches::NotePresentQueued(frame->present_id, frame->game_frame, frame->submitted,
                                           frame->desired_time);
        if (is_main_window) {
            pacer.NoteQueued(frame->present_id, std::chrono::steady_clock::now());
        }
#ifdef RF_WAYLAND_OUTPUT
        if (hud)
            hud->BeforePresent(emu_window.GetWindowInfo().render_surface);
#endif
        if (own_queue) {
            submit_lock.unlock();
            // Another window may be presenting on that queue
            std::scoped_lock present_lock{scheduler.present_mutex};
            swapchain.Present(frame->present_id, frame->desired_time);
        } else {
            swapchain.Present(frame->present_id, frame->desired_time);
        }
    }

    CheckRefreshRequest();
    if (frame->present_id != 0) {
        // Asking the display can take a while: not something to hold up submissions for
        std::scoped_lock surface_lock{recreate_surface_mutex};
        for (const vk::PastPresentationTimingGOOGLE& timing : swapchain.TakePresentTimings()) {
            pacer.NoteDisplayed(timing.presentID, timing.actualPresentTime,
                                static_cast<s64>(timing.presentMargin));
            Common::Hitches::NotePresentShown(timing.presentID, timing.actualPresentTime,
                                              timing.presentMargin);
        }
    }
}

vk::RenderPass PresentWindow::CreateRenderpass(vk::AttachmentLoadOp load_op,
                                               vk::ImageLayout final_layout) {
    const bool direct = final_layout == vk::ImageLayout::ePresentSrcKHR;
    // An explicit layout transition preserves compatibility with the offscreen render pass used
    // by the shared pipelines and by the secondary window.
    const bool explicit_acquire =
        direct && DirectSurface(emu_window.GetWindowInfo().type) &&
        Frontend::DesktopOutput().Requested(emu_window.isSecondary());
    const vk::AttachmentReference color_ref = {
        .attachment = 0,
        .layout = final_layout == vk::ImageLayout::ePresentSrcKHR
                      ? vk::ImageLayout::eColorAttachmentOptimal
                      : vk::ImageLayout::eGeneral,
    };

    const vk::SubpassDescription subpass = {
        .pipelineBindPoint = vk::PipelineBindPoint::eGraphics,
        .inputAttachmentCount = 0,
        .pInputAttachments = nullptr,
        .colorAttachmentCount = 1u,
        .pColorAttachments = &color_ref,
        .pResolveAttachments = 0,
        .pDepthStencilAttachment = nullptr,
    };

    const vk::AttachmentDescription color_attachment = {
        .format = direct ? swapchain.GetSurfaceFormat().format : offscreen_format,
        .loadOp = load_op,
        .storeOp = vk::AttachmentStoreOp::eStore,
        .stencilLoadOp = vk::AttachmentLoadOp::eDontCare,
        .stencilStoreOp = vk::AttachmentStoreOp::eDontCare,
        // A blit transitions the image explicitly, including on surfaces where
        // a normal draw acquires implicitly. Keep the same subpass dependencies.
        .initialLayout = explicit_acquire || load_op == vk::AttachmentLoadOp::eLoad
                             ? vk::ImageLayout::eColorAttachmentOptimal
                             : vk::ImageLayout::eUndefined,
        .finalLayout = final_layout,
    };

    // An image of the swapchain is the one to draw into from when its semaphore was waited for, which
    // is at this stage
    const vk::SubpassDependency from_acquire = {
        .srcSubpass = VK_SUBPASS_EXTERNAL,
        .dstSubpass = 0,
        .srcStageMask = vk::PipelineStageFlagBits::eColorAttachmentOutput,
        .dstStageMask = vk::PipelineStageFlagBits::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits::eNone,
        .dstAccessMask = vk::AccessFlagBits::eColorAttachmentWrite |
                         vk::AccessFlagBits::eColorAttachmentRead,
    };
    const vk::RenderPassCreateInfo renderpass_info = {
        .attachmentCount = 1,
        .pAttachments = &color_attachment,
        .subpassCount = 1,
        .pSubpasses = &subpass,
        .dependencyCount = direct && !explicit_acquire ? 1u : 0u,
        .pDependencies = direct && !explicit_acquire ? &from_acquire : nullptr,
    };

    return instance.GetDevice().createRenderPass(renderpass_info);
}

} // namespace Vulkan
