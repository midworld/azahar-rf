// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <catch2/catch_test_macros.hpp>
#include <nihstro/shader_bytecode.h>
#include "video_core/pica/parallel_geometry.h"
#include "video_core/pica/shader_setup.h"
#include "video_core/pica/shader_unit.h"
#include "video_core/pica/triangle_clip.h"

namespace Pica::GeometryChecks {
TEST_CASE("Speculation rejects unsupported reachable GS instructions", "[parallel_gs]") {
    using Op = nihstro::OpCode::Id;
    ShaderSetup gs;
    gs.uniforms = {};
    const auto put = [&](u32 pc, Op opcode, u32 dest = 0, u32 id = 0) {
        nihstro::Instruction ins{};
        ins.opcode.Assign(opcode);
        if (opcode == Op::JMPU || opcode == Op::JMPC) {
            ins.flow_control.dest_offset.Assign(dest);
            ins.flow_control.bool_uniform_id.Assign(id);
        }
        gs.UpdateProgramCode(pc, ins.hex);
    };
    put(0, Op::SETEMIT);
    put(1, Op::EMIT);
    put(2, Op::END);
    REQUIRE(BoundedProgram(gs));
    put(0, Op::JMPC, 3);
    put(3, Op::LOOP);
    REQUIRE_FALSE(BoundedProgram(gs));
    put(3, Op::JMPC, 0);
    REQUIRE_FALSE(BoundedProgram(gs));
    put(3, Op::END);
    REQUIRE(BoundedProgram(gs));
    put(0, Op::JMPU, 3, 15);
    REQUIRE_FALSE(BoundedProgram(gs));
    put(0, Op::JMPU, 3, 1);
    put(3, Op::CALL);
    REQUIRE(BoundedProgram(gs));
    gs.uniforms.b[1] = true;
    REQUIRE_FALSE(BoundedProgram(gs));
    gs.entry_point = MAX_PROGRAM_CODE_LENGTH - 1;
    put(gs.entry_point, Op::EMIT);
    REQUIRE_FALSE(BoundedProgram(gs));
    gs.entry_point = 0;
    for (u32 i = 0; i < 65; ++i)
        put(i, Op::EMIT);
    put(65, Op::END);
    REQUIRE_FALSE(BoundedProgram(gs));
}

TEST_CASE("Chunk joins check both banks and all emulated emitter state", "[parallel_gs]") {
    GeometryShaderUnit a, b;
    a.emitter = {};
    b.emitter = {};
    REQUIRE(SameState(a, b));
    const auto check = [&](auto& value) {
        auto* bytes = reinterpret_cast<unsigned char*>(&value);
        for (size_t i = 0; i < sizeof(value); ++i) {
            bytes[i] ^= 1;
            REQUIRE_FALSE(SameState(a, b));
            bytes[i] ^= 1;
        }
    };
    check(b.address_registers);
    check(b.conditional_code);
    check(b.input);
    check(b.temporary);
    check(b.output);
    check(b.output_bank);
    check(b.emitter.output_mask);
    check(b.emitter.emit_state.raw);
    check(b.emitter.buffer);
    REQUIRE(SameState(a, b));
}

TEST_CASE("The first triangle stays serial even after empty groups", "[parallel_gs]") {
    TriangleClip clip{};
    REQUIRE_FALSE(clip.HasTriangle());
    clip.Append(TriangleClip::Continuation(), false);
    REQUIRE_FALSE(clip.HasTriangle());
    std::array<AttributeBuffer, 3> outside{};
    for (auto& vertex : outside)
        vertex[0].x = f24::FromFloat32(4.f);
    REQUIRE_FALSE(clip.Reject(outside, 1));
    REQUIRE(clip.HasTriangle());
    auto worker = TriangleClip::Continuation();
    REQUIRE(worker.Reject(outside, 1));
}
} // namespace Pica::GeometryChecks
