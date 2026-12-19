// Licensed under GPLv3 or any later version
#pragma once

#include <cmath>
#include <limits>
#include <optional>
#include "common/common_types.h"
#include "core/frontend/emu_window.h"

namespace Vulkan::TurnipOutput {

constexpr bool SupportsSurface(Frontend::WindowSystemType type) {
    using Frontend::WindowSystemType;
    return type == WindowSystemType::Wayland || type == WindowSystemType::Android;
}

struct Device {
    Frontend::WindowSystemType surface;
    bool turnip;
    u32 vendor;
    u32 chip;
    u32 mesa;
    bool copy_commands2;
    bool rotated_copy;
};

// Turnip uses the same rotated blit path on A6xx, A7xx and A8xx. Mesa
// reports the low 32 bits of chip_id, including the newer 0x43/0x44 IDs.
constexpr bool SupportsChip(u32 chip) {
    // Mesa inserts a wait-for-idle around blits on A615/616/618/619
    // (blit_wfi_quirk) and A630 (QCTDD04536579). Keep the draw path there.
    switch (chip >> 8) {
    case 0x060105:
    case 0x060106:
    case 0x060108:
    case 0x060109:
    case 0x060300:
        return false;
    }
    const u32 family = chip >> 24;
    return family == 0x06 || family == 0x07 || family == 0x43 || family == 0x44;
}

constexpr bool SupportsDevice(const Device& device) {
    constexpr u32 qualcomm = 0x5143;
    constexpr u32 min_mesa = (26u << 22) | (3u << 12) | 2u;
    return SupportsSurface(device.surface) && device.turnip && device.vendor == qualcomm &&
           SupportsChip(device.chip) && device.mesa >= min_mesa && device.copy_commands2 &&
           device.rotated_copy;
}

// Android composes both screens into one window. Each Wayland window shows a single screen.
#ifdef __ANDROID__
inline constexpr u32 MaxScreens = 2;
#else
inline constexpr u32 MaxScreens = 1;
#endif

// Wayland keeps the original eligibility: one landscape screen without a flip.
constexpr bool SupportsLayout(bool top, bool bottom, bool landscape, bool flipped) {
    if constexpr (MaxScreens == 1) {
        return top != bottom && landscape && !flipped;
    } else {
        return top || bottom;
    }
}

struct Rect {
    u32 left, top, right, bottom;
};

constexpr bool Disjoint(Rect a, Rect b) {
    return a.right <= b.left || b.right <= a.left || a.bottom <= b.top || b.bottom <= a.top;
}

struct Extent {
    u32 width, height;
};

constexpr bool MatchesFrame(Extent layout, u32 angle, Extent frame) {
    const bool swap = angle == 90 || angle == 270;
    return (swap ? layout.height : layout.width) == frame.width &&
           (swap ? layout.width : layout.height) == frame.height;
}

struct Region {
    Rect dst;
    Extent extent;
    u32 rotation;
};

inline std::optional<s32> Texel(float coord, u32 size) {
    if (!(coord >= 0.f && coord <= 1.f) || size == 0 || size > std::numeric_limits<s32>::max()) {
        return std::nullopt;
    }
    const double p = static_cast<double>(coord) * size;
    const double rounded = std::round(p);
    if (std::abs(p - rounded) > 0.001) {
        return std::nullopt;
    }
    return static_cast<s32>(rounded);
}

// Compose the screen orientation in ScreenVertices with the swapchain pre-rotation.
// A quarter turn plus a single mirror requires a transpose, a 3D draw in Turnip.
constexpr std::optional<Region> Transform(Rect rect, Extent layout, u32 angle, bool flip_x,
                                          bool flip_y, bool landscape = true, bool flipped = false) {
    const auto [l, t, r, b] = rect;
    const auto [w, h] = layout;
    if (r > w || b > h || l >= r || t >= b) {
        return std::nullopt;
    }
    const u32 orientation = (landscape ? 270u : 180u) + (flipped ? 180u : 0u);
    const u32 rotation = (orientation + angle) % 360;
    if (rotation % 180 && flip_x != flip_y) {
        return std::nullopt;
    }
    switch (angle) {
    case 0:
        return Region{rect, layout, rotation};
    case 90:
        return Region{{h - b, l, h - t, r}, {h, w}, rotation};
    case 180:
        return Region{{w - r, h - b, w - l, h - t}, layout, rotation};
    case 270:
        return Region{{t, w - r, b, w - l}, {h, w}, rotation};
    default:
        return std::nullopt;
    }
}

} // namespace Vulkan::TurnipOutput
