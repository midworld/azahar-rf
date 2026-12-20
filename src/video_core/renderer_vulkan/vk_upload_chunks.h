// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <algorithm>
#include <limits>
#include "common/common_types.h"

namespace Vulkan {

struct UploadChunk {
    u32 x, y, width, height;
    u64 offset;
    u32 bytes;
};

// Input is tightly packed in format blocks. Prefer whole block rows. Even a single row
// may need multiple copies if allocation pressure reduced the size of the staging ring.
template <typename Emit>
bool ForEachUploadChunk(u32 width, u32 height, u32 block_width, u32 block_height, u32 block_bytes,
                        u64 data_size, u64 capacity, Emit emit) {
    if (!width || !height || !block_width || !block_height || !block_bytes ||
        capacity < block_bytes) {
        return false;
    }
    const u64 columns = 1 + (width - 1) / block_width;
    const u64 rows = 1 + (height - 1) / block_height;
    if (columns * rows > data_size / block_bytes) {
        return false;
    }
    const u64 limit = std::min<u64>(capacity, std::numeric_limits<u32>::max()) / block_bytes;
    const u64 step = std::max<u64>(1, limit / columns);
    for (u64 row = 0; row < rows; row += step) {
        const u64 count = std::min(rows - row, step);
        for (u64 col = 0; col < columns; col += limit) {
            const u64 span = std::min(columns - col, limit);
            const u32 x = static_cast<u32>(col * block_width);
            const u32 y = static_cast<u32>(row * block_height);
            emit(UploadChunk{
                .x = x,
                .y = y,
                .width = static_cast<u32>(std::min<u64>(width - x, span * block_width)),
                .height = static_cast<u32>(std::min<u64>(height - y, count * block_height)),
                .offset = (row * columns + col) * block_bytes,
                .bytes = static_cast<u32>(span * count * block_bytes),
            });
        }
    }
    return true;
}

} // namespace Vulkan
