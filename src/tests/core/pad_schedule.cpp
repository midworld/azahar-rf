// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <vector>
#include <catch2/catch_test_macros.hpp>
#include "core/core_timing.h"
#include "core/hle/service/hid/hid.h"
#include "video_core/gpu.h"

namespace {
using namespace Service::HID;
constexpr s64 period = Module::pad_update_ticks;
constexpr s64 frame = VideoCore::FRAME_TICKS;
constexpr s64 checkpoint = period / 4;

TEST_CASE("A saved checkpoint rejoins the periodic pad timer once", "[hid][pad_schedule]") {
    for (s64 at : {checkpoint, period - 1, period, period + 1, 2 * period, 3 * period + 1}) {
        auto step = PadSchedule::OnTimer(period, PadSchedule::legacy_checkpoint, at - checkpoint);
        int samples = step.sample ? 1 : 0;
        while (step.next_ticks <= 0) {
            REQUIRE(samples < 4);
            step = PadSchedule::OnTimer(period, 0, -step.next_ticks);
            samples += step.sample;
        }
        CHECK(samples == at / period);
        CHECK(at + step.next_ticks == (samples + 1) * period);
    }
}

TEST_CASE("Two VBlanks retain every pad and touch entry", "[hid][pad_schedule]") {
    for (bool restored : {false, true}) {
        Core::Timing timing(1, 100, 0);
        auto timer = timing.GetTimer(0);
        timer->Advance();
        timer->SetNextSlice();
        std::vector<s64> samples;
        Core::TimingEventType* pad{};
        const auto update = [&](std::uintptr_t tag, s64 late) {
            const auto step = PadSchedule::OnTimer(period, tag, late);
            if (step.sample) {
                samples.push_back(timer->GetTicks());
            }
            timing.ScheduleEvent(step.next_ticks, pad);
        };
        pad = timing.RegisterEvent("pad", update);
        if (restored) {
            samples.push_back(0);
            timing.ScheduleEvent(checkpoint, pad, PadSchedule::legacy_checkpoint);
        } else {
            update(0, 0);
        }
        auto* vblank = timing.RegisterEvent("vblank", [&](std::uintptr_t, s64) {
            timing.RemoveEvent(pad);
            update(0, 0);
        });
        timing.ScheduleEvent(frame, vblank);
        while (timer->GetTicks() < 2 * frame) {
            timer->SetNextSlice(2 * frame - timer->GetTicks());
            REQUIRE(timer->GetDowncount() > 0);
            timer->Idle();
            timer->Advance();
        }
        const SharedMem memory{};
        REQUIRE(samples.size() == memory.pad.entries.size());
        REQUIRE(samples.size() == memory.touch.entries.size());
        for (std::size_t i = 0; i < samples.size(); ++i) {
            CHECK(samples[i] == static_cast<s64>(i / 4) * frame + static_cast<s64>(i % 4) * period);
        }
    }
}
} // namespace
