// Copyright 2026 Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <catch2/catch_test_macros.hpp>
#include "common/scope_exit.h"
#include "common/settings.h"
#include "core/file_sys/bundled_mods.h"
#include "core/frontend/dual_refresh.h"
#include "core/frontend/emu_window.h"
#include "core/frontend/input.h"

TEST_CASE("The picker and loader agree on refresh metadata", "[core][dual_refresh]") {
    FileSys::BundledMods::Info mod;
    CHECK(mod.IsStandardRate());
    CHECK_FALSE(mod.IsDoubleRate());
    mod.fps = 120;
    CHECK_FALSE(mod.IsStandardRate());
    CHECK_FALSE(mod.IsDoubleRate());
    mod.refresh = 2;
    CHECK(mod.IsDoubleRate());
    mod.wide = true;
    CHECK_FALSE(mod.IsDoubleRate());
    mod.wide = false;
    mod.addon = true;
    CHECK_FALSE(mod.IsDoubleRate());
    mod.refresh = 1;
    mod.fps = 30;
    CHECK(mod.IsStandardRate());
}

#ifndef ANDROID
TEST_CASE("Double-rate mods need fresh timing from both ordered outputs", "[core][dual_refresh]") {
    using namespace std::chrono_literals;
    Frontend::DualRefresh pair;
    auto& top = pair.Window(false);
    auto& bottom = pair.Window(true);
    REQUIRE_FALSE(pair.ReadyForBoot());
    top.Update(8333333ns, true);
    for (auto slow : {-1ns, 0ns, 8400000ns, 11111111ns, 16666667ns}) {
        bottom.Update(slow, true);
        CHECK_FALSE(pair.ReadyForBoot());
    }
    bottom.Update(6944444ns, false);
    CHECK_FALSE(pair.ReadyForBoot());
    bottom.Update(8341675ns, true);
    CHECK(pair.ReadyForBoot());
    const auto first = pair.Request();
    CHECK_FALSE(pair.Confirmed(first));
    top.Update(8333333ns, true, first);
    CHECK_FALSE(pair.Confirmed(first));
    bottom.Update(6944444ns, true, first);
    REQUIRE(pair.Confirmed(first));
    const auto next = pair.Request();
    top.Update(8333333ns, true, next);
    CHECK_FALSE(pair.Confirmed(next));
    bottom.Update(16666667ns, true, next);
    CHECK_FALSE(pair.Confirmed(first));
    CHECK_FALSE(pair.ReadyForBoot());
    bottom.Update(8333333ns, true, next);
    REQUIRE(pair.Confirmed(next));
    top.Invalidate();
    CHECK_FALSE(pair.Confirmed(next));
    CHECK_FALSE(pair.ReadyForBoot());
    top.Update(8333333ns, true);
    CHECK_FALSE(pair.Confirmed(next));
    pair.Reset();
    CHECK_FALSE(pair.ReadyForBoot());
}

namespace {

class LayoutWindow final : public Frontend::EmuWindow {
public:
    explicit LayoutWindow(bool secondary) : EmuWindow(secondary) {}
    void PollEvents() override {}
};

} // Anonymous namespace

TEST_CASE("Separate windows use the displayed screen's minimum and touch area",
          "[core][framebuffer_layout]") {
    auto& settings = Settings::values;
    const auto old_layout = settings.layout_option.GetValue();
    const bool old_swap = settings.swap_screen.GetValue();
    const bool old_upright = settings.upright_screen.GetValue();
    SCOPE_EXIT({
        settings.layout_option = old_layout;
        settings.swap_screen = old_swap;
        settings.upright_screen = old_upright;
        Input::UnregisterFactory<Input::TouchDevice>("emu_window");
    });

    settings.layout_option = Settings::LayoutOption::SeparateWindows;
    LayoutWindow primary{false};
    LayoutWindow secondary{true};
    for (bool swapped : {false, true}) {
        settings.swap_screen = swapped;
        auto& top = swapped ? secondary : primary;
        auto& bottom = swapped ? primary : secondary;
        for (bool upright : {false, true}) {
            CAPTURE(swapped, upright);
            settings.upright_screen = upright;
            const auto top_size = upright ? std::pair{240u, 400u} : std::pair{400u, 240u};
            const auto bottom_size = upright ? std::pair{240u, 320u} : std::pair{320u, 240u};
            top.UpdateCurrentFramebufferLayout(1, 1);
            CHECK(top.GetActiveConfig().min_client_area_size == top_size);
            CHECK(top.GetFramebufferLayout().top_screen_enabled);
            CHECK_FALSE(top.GetFramebufferLayout().bottom_screen_enabled);

            for (unsigned scale : {1u, 2u}) {
                CAPTURE(scale);
                const auto width = bottom_size.first * scale;
                const auto height = bottom_size.second * scale;
                bottom.UpdateCurrentFramebufferLayout(width, height);
                const auto& layout = bottom.GetFramebufferLayout();
                CHECK(bottom.GetActiveConfig().min_client_area_size == bottom_size);
                CHECK(layout.width == width);
                CHECK(layout.height == height);
                CHECK_FALSE(layout.top_screen_enabled);
                CHECK(layout.bottom_screen_enabled);
                CHECK(layout.bottom_screen.left == 0);
                CHECK(layout.bottom_screen.top == 0);
                CHECK(layout.bottom_screen.right == width);
                CHECK(layout.bottom_screen.bottom == height);
                for (unsigned x : {0u, width - 1}) {
                    for (unsigned y : {0u, height - 1}) {
                        CHECK(layout.IsWithinTouchscreen(x, y));
                    }
                }
                CHECK_FALSE(layout.IsWithinTouchscreen(width, 0));
                CHECK_FALSE(layout.IsWithinTouchscreen(0, height));
            }
        }
    }
}

TEST_CASE("Separate windows apply the selected aspect ratio to the top screen",
          "[core][framebuffer_layout]") {
    auto& settings = Settings::values;
    const auto old_ratio = settings.aspect_ratio.GetValue();
    const auto old_swap = settings.swap_screen.GetValue();
    SCOPE_EXIT({
        settings.aspect_ratio = old_ratio;
        settings.swap_screen = old_swap;
    });

    settings.aspect_ratio = Settings::AspectRatio::R16_9;
    for (const bool swap : {false, true}) {
        settings.swap_screen = swap;
        for (const bool upright : {false, true}) {
            CAPTURE(swap, upright);
            const auto top = Layout::SeparateWindowsLayout(upright ? 1080 : 1920,
                                                            upright ? 1920 : 1080, swap, upright);
            const auto bottom = Layout::SeparateWindowsLayout(upright ? 960 : 1280,
                                                               upright ? 1280 : 960, !swap, upright);
            CHECK(top.top_screen.GetWidth() == top.width);
            CHECK(top.top_screen.GetHeight() == top.height);
            CHECK(bottom.bottom_screen.GetWidth() == bottom.width);
            CHECK(bottom.bottom_screen.GetHeight() == bottom.height);
        }
    }
}
#endif
