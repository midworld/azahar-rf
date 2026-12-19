// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Reverse dependency walk adapted from Azahar #2918, pica_fs_config.cpp.
#pragma once
#include <array>
#include "video_core/shader/generator/pica_fs_config.h"

namespace Vulkan::TevUsage {
using Config = Pica::Shader::FSConfig;
using Raw = Pica::Shader::TevStageConfigRaw;
using Stage = Pica::TexturingRegs::TevStageConfig;
using Input = Stage::Source;
constexpr u32 RGB = 7, Alpha = 8;

struct Inputs {
    std::array<u32, 16> channels{};
    u32 Read(Input source) const {
        return channels[static_cast<u32>(source)];
    }
};

constexpr unsigned Count(u32 operation) {
    constexpr unsigned counts[]{1, 2, 2, 2, 3, 2, 2, 2, 3, 3};
    return counts[operation];
}

inline Inputs Analyze(std::array<Raw, 6>& stages, u32& updates) {
    Inputs inputs;
    std::array<u32, 6> out{}, buffer{};
    out.back() = RGB | Alpha;
    u32 kept = 0;
    for (int i = 5; i >= 0; --i) {
        auto& stage = stages[i];
        const u32 writes = i < 4 ? ((updates >> i & 1) * RGB |
                                    (updates >> (i + 4) & 1) * Alpha) : 0;
        const u32 live = buffer[i] & writes;
        if (live & RGB) kept |= 1u << i;
        if (live & Alpha) kept |= 1u << (i + 4);
        if (i) buffer[i-1] |= buffer[i] & ~writes;
        const u32 need = out[i] | live;
        const Stage original = stage;
        const bool pass = (stage.sources_raw & 0xf000f) == 0xf000f &&
                          !(stage.modifiers_raw & 0x700f) && !(stage.ops_raw & 0xf000f) &&
                          original.GetColorMultiplier() == 1 && original.GetAlphaMultiplier() == 1;
        if (!need || pass) {
            stage = {0xf000f, 0, 0, 0};
            if (i) out[i-1] |= need;
            continue;
        }
        const bool dot_rgba = (stage.ops_raw & 15) == 7;
        Raw result{};
        for (u32 a : {0u, 1u}) {
            const u32 off = a * 16;
            if (dot_rgba && a) {
                result.scales_raw |= stage.scales_raw & 0x30000;
                continue;
            }
            if (!dot_rgba && !(need & (a ? Alpha : RGB))) {
                result.sources_raw |= 15u << off;
                continue;
            }
            u32 op = (stage.ops_raw >> off) & 15;
            u32 sources = stage.sources_raw >> off & 0xfff;
            u32 mods = stage.modifiers_raw >> (12*a) & (a ? 0x777u : 0xfffu);
            // Previous reads operand 3 at stage 0, except for a true no-op above.
            if (i == 0) {
                for (u32 j = 0; j < 8; j += 4) {
                    if ((sources >> j & 15) == 15)
                        sources = (sources & ~(15u << j)) | ((sources >> 8) << j);
                }
            }
            result.ops_raw |= op << off;
            result.scales_raw |= stage.scales_raw & (3u << off);
            for (u32 j = 0; j < Count(op)*4; j += 4) {
                const u32 src = sources >> j & 15;
                const u32 mod = mods >> j & 15;
                result.sources_raw |= src << (off+j);
                result.modifiers_raw |= mod << (12*a+j);
                constexpr u32 color[]{7,8,1,15,2,15,4,15};
                constexpr u32 alpha[]{8,1,2,4};
                const u32 channels = a ? alpha[mod/2] : color[mod/2];
                if (src == static_cast<u32>(Input::Previous)) {
                    if (i) out[i-1] |= channels;
                } else if (src == static_cast<u32>(Input::PreviousBuffer)) {
                    // Buffer writes become visible two stages later.
                    if (i >= 2) buffer[i-2] |= channels;
                } else {
                    inputs.channels[src] |= channels;
                }
            }
        }
        stage = result;
    }
    updates = kept;
    return inputs;
}

inline u32 Prepare(Config& fs, const Pica::RegsInternal& regs) {
    for (const auto& stage : fs.texture.tev_stages) {
        const u32 alpha = stage.ops_raw >> 16 & 15;
        if ((stage.ops_raw & 15) > 9 || alpha > 9 || alpha == 6 || alpha == 7)
            return 7;
        // Keep ambiguous self-referential stage zero unchanged.
        if (&stage == &fs.texture.tev_stages.front() &&
            ((stage.sources_raw & 0xf00) == 0xf00 || (stage.sources_raw & 0xf000000) == 0xf000000))
            return 7;
    }
    u32 updates = fs.texture.combiner_buffer_input;
    const auto inputs = Analyze(fs.texture.tev_stages, updates);
    fs.texture.combiner_buffer_input.Assign(updates);
    auto& lighting = fs.lighting;
    if (!inputs.Read(Input::PrimaryFragmentColor) && !inputs.Read(Input::SecondaryFragmentColor))
        lighting.enable.Assign(0);
    // A secondary component can affect the result through either colour or alpha
    // operands. Fresnel alpha is independent and must never be masked here.
    const u32 required = inputs.Read(Input::SecondaryFragmentColor) & RGB;
    if (lighting.enable && required != RGB) {
        const auto black = [required](const auto& c) {
            return (!(required & 1) || !c.r) && (!(required & 2) || !c.g) &&
                   (!(required & 4) || !c.b);
        };
        for (u32 i = 0; i < lighting.src_num; ++i) {
            auto& slot = lighting.lights[i];
            const auto& light = regs.lighting.light[slot.num];
            slot.specular_0_zero.Assign(black(light.specular_0));
            slot.specular_1_zero.Assign(black(light.specular_1));
        }
    }
    // As in RF 1fcb439, include implicit texture reads outside the combiner.
    // Keep bump and shadow inputs even if a fallback shader loads them eagerly.
    u32 units = 0;
    for (u32 unit = 0; unit < 3; ++unit) {
        if (inputs.channels[static_cast<u32>(Input::Texture0) + unit])
            units |= 1u << unit;
    }
    if (!regs.lighting.disable) {
        const auto& c = regs.lighting.config0;
        if (c.bump_mode != Pica::LightingRegs::LightingBumpMode::None)
            units |= 1u << c.bump_selector.Value();
        if (c.enable_shadow)
            units |= 1u << c.shadow_selector.Value();
    }
    return units & 7;
}
} // namespace Vulkan::TevUsage
