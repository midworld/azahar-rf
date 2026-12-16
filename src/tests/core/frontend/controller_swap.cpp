// Copyright 2026 Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <catch2/catch_test_macros.hpp>
#include "common/scope_exit.h"
#include "core/frontend/controller_swap.h"

TEST_CASE("Controller swap preserves both controls across mapping changes", "[controller_swap]") {
    using namespace Settings::NativeButton;
    const bool previous = Input::swap_left_stick_dpad.exchange(false);
    SCOPE_EXIT({ Input::swap_left_stick_dpad = previous; });

    Settings::InputProfile profile{};
    for (const auto button : {Up, Down, Left, Right}) {
        profile.buttons[button] = "engine:sdl";
    }
    Common::ParamPackage wrapper{{"engine", "analog_from_button"},
                                 {"up", "engine:sdl,button:0"},
                                 {"down", "engine:sdl,button:1"},
                                 {"left", "engine:sdl,button:2"},
                                 {"right", "engine:sdl,button:3"}};
    auto& analog = profile.analogs[Settings::NativeAnalog::CirclePad];
    bool supported = true;
    SECTION("direct axes") {
        analog = "engine:sdl,axis_x:0,axis_y:1";
    }
    SECTION("controller stick with a keyboard D-Pad") {
        analog = "engine:sdl,axis_x:0,axis_y:1";
        for (const auto button : {Up, Down, Left, Right}) {
            profile.buttons[button] = "engine:keyboard,code:70";
        }
        supported = false;
    }
    SECTION("mixed D-Pad cannot replace the entire stick") {
        analog = "engine:sdl,axis_x:0,axis_y:1";
        profile.buttons[Right] = "engine:keyboard,code:70";
        supported = false;
    }
    SECTION("incomplete D-Pad with a button-mapped stick") {
        analog = wrapper.Serialize();
        profile.buttons[Down].clear();
        supported = false;
    }
    SECTION("four controller buttons") {
        analog = wrapper.Serialize();
    }
    SECTION("optional controller diagonal") {
        wrapper.Set("down_left", "engine:sdl,button:4");
        analog = wrapper.Serialize();
    }
    SECTION("keyboard direction in the wrapper") {
        wrapper.Set("left", "engine:keyboard,code:70");
        analog = wrapper.Serialize();
        supported = false;
    }
    SECTION("keyboard diagonal in the wrapper") {
        wrapper.Set("down_left", "engine:keyboard,code:70");
        analog = wrapper.Serialize();
        supported = false;
    }
    SECTION("incomplete wrapper") {
        wrapper.Erase("up");
        analog = wrapper.Serialize();
        supported = false;
    }

    Input::ControllerSwap swap;
    swap.Configure(profile);
    for (const bool enabled : {false, true, false}) {
        Input::swap_left_stick_dpad = enabled;
        float x = -0.70710678f;
        float y = -0.70710678f;
        const auto pad = swap.Route({true, false, true, false}, x, y);
        const bool exchanged = enabled && supported;
        CHECK(pad.right == !exchanged);
        CHECK(pad.up == !exchanged);
        CHECK(pad.left == exchanged);
        CHECK(pad.down == exchanged);
        CHECK(x == (exchanged ? 0.70710678f : -0.70710678f));
        CHECK(y == x);

        x = y = 0;
        const auto released = swap.Route({}, x, y);
        CHECK_FALSE(released.right);
        CHECK_FALSE(released.left);
        CHECK_FALSE(released.up);
        CHECK_FALSE(released.down);
        CHECK(x == 0);
        CHECK(y == 0);
    }
}
