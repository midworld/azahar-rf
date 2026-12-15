// Copyright 2026 Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#include <array>
#include <cstring>
#include <memory>
#include <catch2/catch_test_macros.hpp>
#include "common/scope_exit.h"
#include "common/settings.h"
#include "core/arm/nce/nce_session.h"
#include "core/arm/nce/nce_support.h"
#include "core/core.h"
#include "core/memory.h"

// Requires an AArch32-capable host and the runner in ../libexec/azahar beside bin/tests.
TEST_CASE("NCE mirrors the executing core's table and isolates private code", "[.][nce]") {
    using Core::NCE::Session;
    REQUIRE_FALSE(Core::NCE::RunnerPath().empty());
    const auto old_jit = Settings::values.use_cpu_jit.GetValue();
    const auto old_nce = Settings::values.use_native_execution.GetValue();
    SCOPE_EXIT({
        Settings::values.use_native_execution = old_nce;
        Settings::values.use_cpu_jit = old_jit;
    });
    Settings::values.use_cpu_jit = true;
    Settings::values.use_native_execution = true;

    // Before a backing exists the table has exactly the same missing view as on mmap failure.
    const auto no_view = std::make_shared<Memory::PageTable>();
    REQUIRE_FALSE(no_view->pointers.HostView());
    Core::System system;
    Memory::MemorySystem memory{system};
    const auto a = std::make_shared<Memory::PageTable>();
    const auto b = std::make_shared<Memory::PageTable>();
    REQUIRE(a->pointers.HostView());
    REQUIRE(b->pointers.HostView());
    auto session = Session::Start(memory, 2);
    REQUIRE(session);
    auto& host = session->GetHost();
    constexpr u32 base = NCE_GUEST_BOTTOM;
    constexpr u32 size = 2 * NCE_PAGE_SIZE;
    constexpr u32 literal = 0x12345678;
    // ldr r0, [pc, #8]; mov r1, #id; svc #0x32. A separate page holds the stub stack.
    const auto map = [&](const auto& table, u32 offset, u32 id) {
        const std::array<u32, 6> code{0xe59f0008, 0xe3a01000 | id, 0xef000032, 0, literal, 1};
        std::memcpy(memory.GetFCRAMPointer(offset), code.data(), sizeof(code));
        memory.MapMemoryRegion(*table, base, size, memory.GetFCRAMRef(offset));
    };
    map(a, 0, 1);
    map(b, size, 2);
    const auto execute = [&](u32 cpu, u32 id, u32 value) {
        REQUIRE(host.Flush());
        auto& core = host.Core(cpu);
        core.regs[13] = base + size;
        core.regs[15] = base;
        core.cpsr = 0x10;
        const auto stop = host.Run(cpu, 100'000'000);
        REQUIRE_FALSE(stop.dead);
        REQUIRE(stop.reason == NCE_STOP_SVC);
        CHECK(stop.arg == 0x32);
        CHECK(core.regs[0] == value);
        CHECK(core.regs[1] == id);
    };

    REQUIRE(session->PrepareRun(a) == Session::Mapping::Changed);
    host.Replace(base + 16, literal, 42);
    execute(0, 1, 42);
    const auto maps = host.GetUsage().maps;
    for (unsigned i = 0; i < 2000; ++i) {
        REQUIRE(session->PrepareRun(a) == Session::Mapping::Current);
    }
    execute(1, 1, 42);
    CHECK(host.GetUsage().maps == maps);

    session->QueueInvalidation(base, 4);
    session->QueueInvalidation(base, 4);
    REQUIRE(session->TakeInvalidations().size() == 1);
    for (u32 i = 0; i < 100'000; ++i) {
        session->QueueInvalidation(base + 4 * (i % 2), 4);
    }
    CHECK(session->TakeInvalidations().size() == NCE_MAX_OPS);
    session->QueueInvalidation(base, 4);
    REQUIRE(session->PrepareRun(b) == Session::Mapping::Changed);
    CHECK_FALSE(session->HasInvalidations());
    CHECK_FALSE(a->pointers.Mirror());
    // Privatizing another word must not reapply A's patch to B's identical literal.
    host.Replace(base + 20, 1, 2);
    execute(1, 2, literal);
    REQUIRE(session->PrepareRun(a) == Session::Mapping::Changed);
    execute(0, 1, literal);

    // Rebind in the same process. Neither a direct MAP nor UNMAP + MAP may copy
    // the previous module's private patch to the new module at the same address.
    for (bool unmap : {false, true}) {
        host.Replace(base + 16, literal, 42);
        execute(0, 1, 42);
        if (unmap) {
            memory.UnmapRegion(*a, base, size);
            REQUIRE(host.Flush());
        }
        map(a, size, 2);
        host.Replace(base + 20, 1, 2);
        execute(0, 2, literal);
        map(a, 0, 1);
    }

    REQUIRE(session->PrepareRun(no_view) == Session::Mapping::NoView);
    CHECK_FALSE(a->pointers.Mirror());
    CHECK_FALSE(no_view->pointers.Mirror());
    REQUIRE(host.Flush());
    const auto flushes = host.GetUsage().flushes;
    REQUIRE(session->PrepareRun(no_view) == Session::Mapping::NoView);
    REQUIRE(host.Flush());
    CHECK(host.GetUsage().flushes == flushes);
    REQUIRE(session->PrepareRun(b) == Session::Mapping::Changed);
    execute(1, 2, literal);
}
