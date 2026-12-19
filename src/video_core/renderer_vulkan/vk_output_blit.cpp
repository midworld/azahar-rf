// Licensed under GPLv3 or any later version

#include <array>
#include "common/settings.h"
#include "core/frontend/emu_window.h"
#include "video_core/renderer_vulkan/renderer_vulkan.h"
#include "video_core/renderer_vulkan/vk_output_blit.h"
#include "video_core/renderer_vulkan/vk_turnip_output.h"

namespace Vulkan {

std::optional<OutputBlit> RendererVulkan::PlanOutputBlit(
    const Frame& frame, const Layout::FramebufferLayout& layout, bool linear) const {
    if (!instance.SupportsRotatedOutput() ||
        !TurnipOutput::MatchesFrame({layout.width, layout.height}, frame_rotation,
                                    {frame.width, frame.height}) ||
        current_pipeline != 0 || preset_runner->Active() ||
        layout.render_3d_mode != Settings::StereoRenderOption::Off ||
        !TurnipOutput::SupportsLayout(layout.top_screen_enabled, layout.bottom_screen_enabled,
                                      layout.is_rotated, layout.is_flipped) ||
        layout.additional_screen_enabled) {
        return std::nullopt;
    }

    OutputBlit plan{};
    plan.rotation = frame_rotation;
    plan.filter = linear ? vk::Filter::eLinear : vk::Filter::eNearest;
    const auto add = [&](u32 id, const Common::Rectangle<u32>& rect, float opacity) {
        if (opacity != 1.f || id >= screen_infos.size()) {
            return false;
        }
        const ScreenInfo& info = screen_infos[id];
        const auto width = layout.is_rotated ? rect.GetHeight() : rect.GetWidth();
        const auto height = layout.is_rotated ? rect.GetWidth() : rect.GetHeight();
        if (!info.blit_source || !info.image || info.upright ||
            !instance.SupportsOutputSource(info.format, linear) ||
            ChoosePresentPipeline(id, width, height) != 0) {
            return false;
        }

        const auto& uv = info.texcoords;
        using TurnipOutput::Texel;
        const auto x0 = Texel(uv.top, info.image_width);
        const auto x1 = Texel(uv.bottom, info.image_width);
        const auto y0 = Texel(uv.left, info.image_height);
        const auto y1 = Texel(uv.right, info.image_height);
        if (!x0 || !y0 || !x1 || !y1 || x0 == x1 || y0 == y1) {
            return false;
        }

        const auto region = TurnipOutput::Transform(
            {rect.left, rect.top, rect.right, rect.bottom}, {layout.width, layout.height},
            frame_rotation, *x1 < *x0, *y1 < *y0, layout.is_rotated, layout.is_flipped);
        if (!region || plan.count == plan.screens.size() ||
            (plan.count && !TurnipOutput::Disjoint(plan.screens[0].dst, region->dst))) {
            return false;
        }
        using Transform = vk::SurfaceTransformFlagBitsKHR;
        constexpr std::array transforms{Transform::eIdentity, Transform::eRotate90,
                                        Transform::eRotate180, Transform::eRotate270};
        plan.transform = transforms[region->rotation / 90];
        plan.extent = region->extent;
        plan.screens[plan.count++] = {info.image, {*x0, *y0}, {*x1, *y1}, region->dst};
        return true;
    };
    if (layout.top_screen_enabled &&
        !add(static_cast<u32>(Settings::values.mono_render_option.GetValue()), layout.top_screen,
             layout.top_opacity)) {
        return std::nullopt;
    }
    if (layout.bottom_screen_enabled && !add(2, layout.bottom_screen, layout.bottom_opacity)) {
        return std::nullopt;
    }
    return plan;
}

bool OutputBlit::TryRecord(vk::CommandBuffer cmd, const Frame& target) const {
    // A late acquire may replace the planned swapchain. Check the actual image
    // before recording anything, so failure can still take the ordinary draw path.
    // Wayland depends on the explicit acquire transition. Android has no such step.
    constexpr bool shared = TurnipOutput::MaxScreens > 1;
    const auto& last = screens.back();
    if (!target.overlay_pass || !target.image_acquired || !target.image ||
        (!shared && !target.explicit_acquire) || target.width != extent.width ||
        target.height != extent.height || target.rotation != rotation || !count ||
        count > screens.size() || target.image == screens[0].source ||
        (shared && count == 2 && target.image == last.source)) {
        return false;
    }
    using A = vk::AccessFlagBits;
    using S = vk::PipelineStageFlagBits;
    using L = vk::ImageLayout;
    constexpr vk::ImageSubresourceRange range{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
    const auto barrier = [&](vk::Image im, vk::AccessFlags before, vk::AccessFlags after,
                             vk::ImageLayout old_layout, vk::ImageLayout new_layout) {
        return vk::ImageMemoryBarrier{.srcAccessMask = before,
                                      .dstAccessMask = after,
                                      .oldLayout = old_layout,
                                      .newLayout = new_layout,
                                      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                      .image = im,
                                      .subresourceRange = range};
    };
    // Keep both sources in GENERAL and transition the destination only once.
    // The screens may be disjoint parts of the same source image.
    const bool different = shared && count == 2 && screens[0].source != last.source;
    const auto transition = [&](bool before) {
        std::array<vk::ImageMemoryBarrier, TurnipOutput::MaxScreens + 1> barriers;
        barriers[0] = before
            ? barrier(target.image, {}, A::eTransferWrite, L::eUndefined, L::eTransferDstOptimal)
            : barrier(target.image, A::eTransferWrite,
                      A::eColorAttachmentRead | A::eColorAttachmentWrite, L::eTransferDstOptimal,
                      L::eColorAttachmentOptimal);
        const u32 sources = different ? TurnipOutput::MaxScreens : 1;
        for (u32 i = 0; i < sources; ++i) {
            barriers[i + 1] = barrier(screens[i].source, before ? A::eMemoryWrite : A::eTransferRead,
                                     before ? A::eTransferRead : A::eMemoryWrite, L::eGeneral,
                                     L::eGeneral);
        }
        cmd.pipelineBarrier(before ? S::eAllCommands : S::eTransfer,
                            before ? S::eTransfer : S::eAllCommands, {}, {}, {},
                            vk::ArrayProxy<const vk::ImageMemoryBarrier>{sources + 1, barriers.data()});
    };
    transition(true);
    const vk::CopyCommandTransformInfoQCOM rotation_info{.transform = transform};
    constexpr vk::ImageSubresourceLayers layer{vk::ImageAspectFlagBits::eColor, 0, 0, 1};
    vk::ImageBlit2KHR copy{
        .pNext = &rotation_info, .srcSubresource = layer, .dstSubresource = layer};
    for (u32 i = 0; i < count; ++i) {
        const auto& screen = screens[i];
        const auto& dst = screen.dst;
        copy.srcOffsets[0] = vk::Offset3D{screen.first.x, screen.first.y, 0};
        copy.srcOffsets[1] = vk::Offset3D{screen.last.x, screen.last.y, 1};
        copy.dstOffsets[0] = vk::Offset3D{static_cast<s32>(dst.left), static_cast<s32>(dst.top), 0};
        copy.dstOffsets[1] = vk::Offset3D{static_cast<s32>(dst.right), static_cast<s32>(dst.bottom), 1};
        cmd.blitImage2KHR(vk::BlitImageInfo2KHR{.srcImage = screen.source,
                                                .srcImageLayout = L::eGeneral,
                                                .dstImage = target.image,
                                                .dstImageLayout = L::eTransferDstOptimal,
                                                .regionCount = 1,
                                                .pRegions = &copy,
                                                .filter = filter});
    }
    transition(false);
    return true;
}
} // namespace Vulkan
