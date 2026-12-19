// Licensed under GPLv3 or any later version
#pragma once

#include <array>
#include "common/common_types.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/renderer_vulkan/vk_turnip_output.h"

namespace Vulkan {

struct Frame;

// Snapshot all visible screens together. A late acquire can reject the entire plan.
// Wayland stores one screen, so the second copy and its barriers compile away.
struct OutputBlit {
    struct Screen {
        vk::Image source;
        vk::Offset2D first, last;
        TurnipOutput::Rect dst;
    };

    std::array<Screen, TurnipOutput::MaxScreens> screens{};
    u32 count{};
    TurnipOutput::Extent extent{};
    u32 rotation{};
    vk::SurfaceTransformFlagBitsKHR transform{};
    vk::Filter filter{};

    bool TryRecord(vk::CommandBuffer cmd, const Frame& target) const;
};
} // namespace Vulkan
