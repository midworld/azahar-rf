// Licensed under GPLv2 or any later version
#pragma once

#include <atomic>
#include "common/common_types.h"

namespace Frontend {

// Publish the logical size and clockwise angle together. A pending frame with
// the old size must not pick up the orientation of a different output.
class OutputRotation {
public:
    void Set(u32 width, u32 height, u32 degrees) {
        const u64 extent = Extent(width, height);
        state.store(extent && degrees ? (u64{degrees} << 32) | extent : 0,
                    std::memory_order_relaxed);
    }

    u32 Get(u32 width, u32 height) const {
        const u64 value = state.load(std::memory_order_relaxed);
        return static_cast<u32>(value) == Extent(width, height) ? static_cast<u32>(value >> 32) : 0;
    }

private:
    static u32 Extent(u32 width, u32 height) {
        return width && height && width <= 65535 && height <= 65535 ? (width << 16) | height : 0;
    }
    std::atomic<u64> state{};
};

} // namespace Frontend
