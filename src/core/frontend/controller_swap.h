// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <atomic>
#include <string>
#include "common/param_package.h"
#include "common/settings.h"

namespace Input {

inline std::atomic_bool swap_left_stick_dpad{false};

// Route the mapped SDL inputs at the normal HID sample, before movie and touch overrides.
// Keep the hysteresis on the sampling thread, separate from the frontend toggle.
class ControllerSwap {
public:
    void Configure(const Settings::InputProfile& profile) {
        using namespace Settings::NativeButton;
        const auto from_pad = [](const std::string& mapping) {
            return Common::ParamPackage{mapping}.Get("engine", "") == "sdl";
        };
        // A partial D-Pad cannot replace both axes. Leave the entire mapping
        // alone instead of making one or more stick directions unreachable.
        can_swap = IsControllerStick(profile.analogs[Settings::NativeAnalog::CirclePad]) &&
                   from_pad(profile.buttons[Right]) && from_pad(profile.buttons[Left]) &&
                   from_pad(profile.buttons[Up]) && from_pad(profile.buttons[Down]);
        held = {};
    }

    struct DPad {
        bool right, left, up, down;
    };

    DPad Route(DPad pad, float& x, float& y) {
        if (!can_swap || !swap_left_stick_dpad.load(std::memory_order_relaxed)) {
            held = {};
            return pad;
        }

        const int dx = pad.right - pad.left;
        const int dy = pad.up - pad.down;
        const auto tilt = [](bool was_held, float value) {
            return value > (was_held ? 0.4f : 0.5f);
        };
        held = {tilt(held.right, x), tilt(held.left, -x), tilt(held.up, y), tilt(held.down, -y)};
        const float scale = dx && dy ? 0.70710678f : 1.0f;
        x = dx * scale;
        y = dy * scale;
        return held;
    }

private:
    static bool IsControllerStick(const std::string& mapping) {
        const Common::ParamPackage analog{mapping};
        const auto engine = analog.Get("engine", "");
        if (engine != "analog_from_button") {
            return engine == "sdl";
        }

        // The wrapper combines directions into a single vector before routing. If a direction
        // is missing or another device can contribute, leave both original controls intact.
        const auto source = [&](const char* direction) {
            return Common::ParamPackage{analog.Get(direction, "engine:null")}.Get("engine", "null");
        };
        for (const auto* direction : {"up", "down", "left", "right"}) {
            if (source(direction) != "sdl") {
                return false;
            }
        }
        for (const auto* direction : {"up_left", "up_right", "down_left", "down_right"}) {
            const auto binding = source(direction);
            if (binding != "null" && binding != "sdl") {
                return false;
            }
        }
        return true;
    }

    bool can_swap = false;
    DPad held{};
};

} // namespace Input
