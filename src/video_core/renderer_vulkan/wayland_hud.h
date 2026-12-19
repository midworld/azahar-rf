// Licensed under GPLv2 or any later version
#pragma once

#include <array>
#include <memory>
#include "common/common_types.h"

namespace Frontend {

// Only the top surface contributes output timestamps. The Qt status timer
// publishes a snapshot, so there is no IPC on the presentation thread.
class WaylandHud {
public:
    static std::unique_ptr<WaylandHud> Create(void* display);
    virtual ~WaylandHud() = default;
    virtual void BeforePresent(void* surface) = 0;
    struct Bitmap {
        static constexpr u32 Width = 912;
        static constexpr u32 Height = 48;
        std::array<u32, Width * Height> rgba{};
    };
    static bool Enabled();
    static void Publish(double game_fps, double speed);
    static void SetBitmap(std::shared_ptr<const Bitmap> bitmap);
    static std::shared_ptr<const Bitmap> CurrentBitmap();
};

} // namespace Frontend
