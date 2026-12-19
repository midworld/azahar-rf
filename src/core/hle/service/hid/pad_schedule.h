// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include "common/common_types.h"

namespace Service::HID {

struct PadSchedule {
    static constexpr s64 frequency = 234;
    static constexpr std::uintptr_t legacy_checkpoint = 1;

    struct Decision {
        bool sample;
        s64 next_ticks;
    };

    // Pad, touch, stick smoothing and both event signals advance together. Never
    // publish an extra entry based on host time. Two VBlanks fill both rings.
    static constexpr Decision OnTimer(s64 period, std::uintptr_t user_data, s64 late) {
        // Older NCE states can contain a timer at 1/4 of the first period.
        // Resume the original periodic chain once, including ordinary catch-up
        // if the checkpoint is delivered after the first deadline.
        if (user_data == legacy_checkpoint) {
            const s64 remaining = period - period / 4 - late;
            if (remaining > 0) {
                return {false, remaining};
            }
            return {true, period + remaining};
        }
        return {true, period - late};
    }
};

} // namespace Service::HID
