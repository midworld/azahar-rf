// Copyright Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include <atomic>
#include <chrono>
#include "common/common_types.h"

namespace Frontend {

// Linux Qt has one game and two presentation threads. Never access a live swapchain
// on the GUI thread. Ask each owner to sample its own output after a successful present.
class DualRefresh {
public:
    // Only the Linux Qt frontend requires both displays to present every VBlank.
    // Other frontends retain their existing host-paced presentation policy.
#if defined(__linux__) && defined(ENABLE_QT) && !defined(__ANDROID__) && !defined(HAVE_LIBRETRO)
    static constexpr bool Required = true;
#else
    static constexpr bool Required = false;
#endif

    // Two VBlanks per 4,481,136 ARM11 ticks. Compare periods, including 119.88 Hz
    // displays, without rounding a slower mode up to 120.
    static constexpr bool Sufficient(std::chrono::nanoseconds period) {
        constexpr auto maximum = std::chrono::nanoseconds{2'240'568LL * 1'000'000'000 / 268'111'856};
        return period.count() > 0 && period <= maximum;
    }

    class Output {
    public:
        // Zero means unusable. One marks a new swapchain before its first presentation.
        void Update(std::chrono::nanoseconds period, bool ordered, u64 request = 1) {
            verified.store(ordered && Sufficient(period) ? request : 0);
        }

        void Invalidate() {
            verified.store(0);
        }

    private:
        friend class DualRefresh;
        std::atomic<u64> verified{};
    };

    Output& Window(bool secondary) {
        return secondary ? bottom : top;
    }

    void Reset() {
        top.Invalidate();
        bottom.Invalidate();
    }

    // The loader runs after renderer construction but before the first emulated frame.
    bool ReadyForBoot() const {
        return top.verified.load() && bottom.verified.load();
    }

    u64 Request() {
        return ++requested;
    }

    u64 Requested() const {
        return requested.load(std::memory_order_relaxed);
    }

    bool Confirmed(u64 request) const {
        return request > 1 && top.verified.load() >= request && bottom.verified.load() >= request;
    }

private:
    Output top;
    Output bottom;
    std::atomic<u64> requested{1};
};

inline DualRefresh dual_refresh;

} // namespace Frontend
