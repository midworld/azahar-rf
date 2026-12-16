// Copyright 2026 Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#include <chrono>
#include <memory>
#include <thread>
#include <catch2/catch_test_macros.hpp>
#include "core/perf_stats.h"

TEST_CASE("A stats update cannot split the CPU timings of a VBlank", "[core][perf]") {
    using namespace std::chrono_literals;
    // PerfStats keeps a large frame history, so avoid putting it on the test thread's stack.
    auto stats = std::make_unique<Core::PerfStats>(0);
    const auto read = [&](auto time) {
        stats->BeginSystemFrame();
        stats->EndSystemFrame();
        return stats->GetAndResetStats(time);
    };

    stats->BeginSVCProcessing();
    stats->BeginIPCProcessing();
    stats->BeginGPUProcessing();
    std::this_thread::sleep_for(1ms);
    stats->EndGPUProcessing();
    const auto partial = read(1ms);
    CHECK(partial.time_gpu == 0);
    CHECK(partial.time_hle_ipc == 0);
    stats->EndIPCProcessing();
    stats->EndSVCProcessing();
    stats->PublishCpuTimes();
    stats->StartSwap();
    std::this_thread::sleep_for(1ms);
    stats->EndSwap();
    const auto between = stats->GetAndResetStats(1500us);
    CHECK(between.time_gpu == 0);
    CHECK(between.time_swap == 0);
    const auto published = read(2ms);
    CHECK(published.time_gpu > 0);
    CHECK(published.time_swap > 0);

    stats->PublishCpuTimes();
    const auto next = read(3ms);
    CHECK(next.time_gpu == 0);
    CHECK(next.time_swap == 0);
    CHECK(next.time_hle_svc == 0);
    CHECK(next.time_hle_ipc == 0);
}
