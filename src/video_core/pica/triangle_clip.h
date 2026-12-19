// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <utility>
#include "video_core/pica/output_vertex.h"
#include "video_core/pica/primitive_assembly.h"
#include "video_core/pica/regs_rasterizer.h"

namespace Pica {

/// A batch-local test on the final GS output. Never bypasses shader execution or an EMIT
/// register write. The rasterizer must preserve clip XYW (a viewport flip is harmless).
class TriangleClip {
public:
    bool HasTriangle() const {
        return !first;
    }

    /// A worker skips the first-triangle exception. Its output is admissible only if
    /// the real prefix did emit a triangle. Empty chunks leave the prefix intact.
    static TriangleClip Continuation() {
        TriangleClip result{};
        result.first = false;
        return result;
    }

    void Append(const TriangleClip& suffix, bool any_visible) {
        if (any_visible || suffix.restore) {
            *this = suffix;
        }
    }

    static bool CanUse(const RasterizerRegs& regs, u32 mask, const PrimitiveAssembler& assembler) {
        if (!assembler.IsEmpty() || assembler.HasWinding() ||
            assembler.GetTopology() != PipelineRegs::TriangleTopology::Shader ||
            !regs.vs_output_total || std::popcount(mask) < static_cast<int>(regs.vs_output_total) ||
            regs.vs_output_attributes[0].raw != 0x03020100) {
            return false;
        }
        // OutputVertex applies later writes to a semantic last.
        for (u32 i = 1; i < regs.vs_output_total; ++i) {
            const auto& attr = regs.vs_output_attributes[i];
            using Map = RasterizerRegs::VSOutputAttributes;
            if (attr.map_x <= Map::POSITION_W || attr.map_y <= Map::POSITION_W ||
                attr.map_z <= Map::POSITION_W || attr.map_w <= Map::POSITION_W) {
                return false;
            }
        }
        return true;
    }

    bool Reject(const std::array<AttributeBuffer, 3>& vertices, u32 attributes) {
        restore = false;
        // Keep a nonempty draw even when the entire batch is outside the viewport.
        if (std::exchange(first, false)) {
            return false;
        }
        u32 common = 15;
        for (const auto& vertex : vertices) {
            const auto& p = vertex[0];
            const float x = p.x.ToFloat32();
            const float y = p.y.ToFloat32();
            const float w = p.w.ToFloat32();
            if (!(std::abs(x) < 1.e15f && std::abs(y) < 1.e15f &&
                  std::abs(p.z.ToFloat32()) < 1.e15f && std::abs(w) < 1.e15f)) {
                return false;
            }
            // Require a common separating plane with slack, without dividing by w.
            const float edge = w + 0.001f + std::abs(w) * 0.02f;
            common &= (x > edge) | ((-x > edge) << 1) | ((y > edge) << 2) | ((-y > edge) << 3);
            if (!common) {
                return false;
            }
        }
        // Another EMIT can overwrite a partial triangle before the batch ends.
        for (std::size_t i = 0; i < last.size(); ++i) {
            std::copy_n(vertices[i].begin(), attributes, last[i].begin());
        }
        restore = true;
        return true;
    }

    void Finish(const RasterizerRegs& regs, PrimitiveAssembler& assembler) const {
        if (restore) {
            assembler.RestoreShaderVertices(OutputVertex(regs, last[0]), OutputVertex(regs, last[1]));
        }
    }

private:
    std::array<AttributeBuffer, 2> last;
    bool first = true;
    bool restore = false;
};

} // namespace Pica
