// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include "video_core/pica/output_vertex.h"

namespace Pica {

class GeometryPipeline;
class ShaderEngine;
class TriangleClip;
class VertexLoader;
struct GeometryShaderUnit;
struct RegsInternal;
struct ShaderSetup;

#ifdef __ANDROID__
/// Only this decoder thread may snapshot inputs for its geometry workers.
void BindGeometryDecoder(const ShaderSetup& setup);
#endif

/// False means no vertex was consumed and the ordinary path must run.
/// The caller has already checked clip semantics and installed its handlers.
bool TryParallelGeometry(const RegsInternal& regs, const VertexLoader& loader, const u8* indices,
                         AttributeBuffer& defaults, const ShaderEngine& engine,
                         const ShaderSetup& vs, ShaderSetup& gs, GeometryShaderUnit& unit,
                         GeometryPipeline& pipeline, TriangleClip& clip);

namespace GeometryChecks {
bool BoundedProgram(const ShaderSetup& gs);
bool SameState(const GeometryShaderUnit& a, const GeometryShaderUnit& b);
} // namespace GeometryChecks
} // namespace Pica
