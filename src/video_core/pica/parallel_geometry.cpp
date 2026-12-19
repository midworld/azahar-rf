// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <algorithm>
#include <array>
#include <bit>
#include <bitset>
#include <cstring>
#include <memory>
#include <new>
#include <semaphore>
#include <span>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>
#include <nihstro/shader_bytecode.h>
#include "common/scope_exit.h"
#include "video_core/gpu.h"
#include "video_core/pica/geometry_pipeline.h"
#include "video_core/pica/parallel_geometry.h"
#include "video_core/pica/regs_internal.h"
#include "video_core/pica/shader_setup.h"
#include "video_core/pica/shader_unit.h"
#include "video_core/pica/triangle_clip.h"
#include "video_core/pica/vertex_loader.h"
#include "video_core/shader/shader.h"

namespace Pica {
namespace GeometryChecks {

// Speculation can take a different branch from serial execution. Follow both
// conditional edges, even when the actual input usually exits early. JMPU is
// uniform for the batch except for b15, which the geometry pipeline changes.
bool BoundedProgram(const ShaderSetup& gs) {
    using Op = nihstro::OpCode::Id;
    const auto& code = gs.GetProgramCode();
    if (gs.entry_point >= code.size())
        return false;
    std::bitset<MAX_PROGRAM_CODE_LENGTH> reached;
    reached.set(gs.entry_point);
    u32 last = gs.entry_point;
    u32 emits = 0;
    for (u32 pc = gs.entry_point; pc <= last; ++pc) {
        if (!reached[pc])
            continue;
        const nihstro::Instruction ins{code[pc]};
        const auto op = ins.opcode.Value().EffectiveOpCode();
        switch (op) {
        case Op::END:
            continue;
        case Op::JMPU: {
            const auto& flow = ins.flow_control;
            if (flow.bool_uniform_id == 15)
                return false;
            if (gs.uniforms.b[flow.bool_uniform_id] == bool(flow.num_instructions & 1))
                break;
            [[fallthrough]];
        }
        case Op::JMPC: {
            const u32 target = ins.flow_control.dest_offset;
            if (target <= pc || target >= code.size())
                return false;
            reached.set(target);
            last = std::max(last, target);
            if (op == Op::JMPU)
                continue;
            break;
        }
        case Op::SETEMIT:
            if (ins.setemit.vertex_id >= 3)
                return false;
            break;
        case Op::EMIT:
            if (++emits > 64)
                return false;
            break;
        case Op::ADD:
        case Op::MUL:
        case Op::MAD:
        case Op::MADI:
        case Op::MOV:
        case Op::DP3:
        case Op::DP4:
        case Op::DPH:
        case Op::DPHI:
        case Op::FLR:
        case Op::RCP:
        case Op::RSQ:
        case Op::CMP:
        case Op::MAX:
        case Op::MIN:
        case Op::NOP:
            break;
        default:
            return false;
        }
        if (pc + 1 >= code.size())
            return false;
        reached.set(pc + 1);
        last = std::max(last, pc + 1);
    }
    return emits != 0;
}

template <class T>
static bool SameBits(const T& a, const T& b) {
    return std::memcmp(&a, &b, sizeof(T)) == 0;
}

// Check both output banks and even a partially emitted triangle. The pointers
// are host callbacks, not emulated state. The next group's uniform inputs are
// overwritten in full, b15 is true, and every other uniform is read-only.
bool SameState(const GeometryShaderUnit& a, const GeometryShaderUnit& b) {
    return SameBits(a.address_registers, b.address_registers) &&
           SameBits(a.conditional_code, b.conditional_code) && SameBits(a.input, b.input) &&
           SameBits(a.temporary, b.temporary) && SameBits(a.output, b.output) &&
           a.output_bank == b.output_bank && a.emitter.emit_state.raw == b.emitter.emit_state.raw &&
           a.emitter.output_mask == b.emitter.output_mask &&
           SameBits(a.emitter.buffer, b.emitter.buffer);
}
} // namespace GeometryChecks

namespace {
using Vector = AttributeBuffer::value_type;
constexpr u32 MaxVertices = 8192;
constexpr u32 MaxAttributes = 8;
constexpr u32 WarmupGroups = 4;
constexpr u32 Workers = 2;

struct Vertex {
    std::array<Vector, MaxAttributes> data;
    bool flip;
};

// Never copy the original handler into a worker. In particular, a worker
// cannot call the rasterizer, touch guest memory, or submit Vulkan commands.
void CopyUnit(GeometryShaderUnit& dst, const GeometryShaderUnit& src, Handlers* handlers) {
    static_cast<ShaderUnit&>(dst) = static_cast<const ShaderUnit&>(src);
    dst.emitter = src.emitter;
    dst.emitter_ptr = &dst.emitter;
    dst.emitter.handlers = handlers;
}

struct Job {
    const ShaderEngine* engine;
    std::span<const Vector> inputs;
    u32 start;
    u32 stride;
    u32 attributes;
    u32 begin;
    u32 end;
    u64 fpcr;
};

class Worker {
public:
    Worker() {
        output.reserve(MaxVertices);
        handlers.vertex_handler = [this](const AttributeBuffer& value) {
            if (output.size() == MaxVertices) {
                overflow = true;
                return;
            }
            auto& v = output.emplace_back();
            v.flip = std::exchange(flip, false);
            std::copy_n(value.begin(), job.attributes, v.data.begin());
        };
        handlers.winding_setter = [this] { flip = true; };
        thread = std::thread([this] {
            for (;;) {
                ready.acquire();
                if (!job.engine)
                    return;
                Run();
                done.release();
            }
        });
    }

    ~Worker() {
        job.engine = nullptr;
        ready.release();
        thread.join();
    }

    void Start(const Job& work, const ShaderSetup& gs, const GeometryShaderUnit& initial) {
        job = work;
        setup.entry_point = gs.entry_point;
        setup.cached_shader = gs.cached_shader;
        setup.uniforms = gs.uniforms;
        CopyUnit(unit, initial, &discard);
        ready.release();
    }

    void Wait() {
        done.acquire();
    }

    bool Commit(ShaderSetup& gs, GeometryShaderUnit& actual, TriangleClip& prefix) const {
        if (overflow || !prefix.HasTriangle() || !GeometryChecks::SameState(actual, boundary)) {
            return false;
        }
        auto* sink = actual.emitter.handlers;
        AttributeBuffer attr{};
        for (const auto& v : output) {
            if (v.flip)
                sink->winding_setter();
            std::copy_n(v.data.begin(), job.attributes, attr.begin());
            sink->vertex_handler(attr);
        }
        prefix.Append(clip, !output.empty());
        CopyUnit(actual, unit, sink);
        gs.uniforms = setup.uniforms;
        return true;
    }

private:
    void Group(u32 i) {
        std::copy_n(job.inputs.data() + i * job.stride, job.stride,
                    setup.uniforms.f.data() + job.start);
        job.engine->Run(setup, unit);
        setup.uniforms.b[15] = true;
    }

    void Run() {
        u64 saved;
        asm volatile("mrs %0, fpcr" : "=r"(saved));
        asm volatile("msr fpcr, %0" ::"r"(job.fpcr) : "memory");
        // Warmup predicts the entry state. Only the exact comparison at the
        // join makes it safe to consume the result, regardless of this length.
        for (u32 i = job.begin - WarmupGroups; i < job.begin; ++i)
            Group(i);
        CopyUnit(boundary, unit, nullptr);
        output.clear();
        overflow = false;
        flip = false;
        clip = TriangleClip::Continuation();
        handlers.clip = &clip;
        handlers.attributes = job.attributes;
        unit.emitter.handlers = &handlers;
        for (u32 i = job.begin; i < job.end && !overflow; ++i)
            Group(i);
        asm volatile("msr fpcr, %0" ::"r"(saved) : "memory");
    }

    Job job{};
    ShaderSetup setup;
    GeometryShaderUnit unit;
    GeometryShaderUnit boundary;
    TriangleClip clip{};
    Handlers discard{[](const AttributeBuffer&) {}, [] {}};
    Handlers handlers{};
    bool overflow{};
    bool flip{};
    std::vector<Vertex> output;
    std::binary_semaphore ready{0}, done{0};
    std::thread thread;
};

struct Pool {
    std::array<Worker, Workers> workers;
    std::array<u32, MaxVertices> ids;
    std::array<Vector, MaxVertices * MaxAttributes> inputs;
};

Pool* GetPool() {
    // Allocate before consuming guest data. A failed start leaves the caller
    // free to process the entire batch normally, including on later frames.
    static thread_local const auto pool = []() -> std::unique_ptr<Pool> {
        try {
            return std::make_unique<Pool>();
        } catch (const std::system_error&) {
            return {};
        } catch (const std::bad_alloc&) {
            return {};
        }
    }();
    return pool.get();
}
} // namespace

#ifdef __ANDROID__
// The Android decoder is a dedicated thread for the lifetime of this GPU.
// A synchronous submission on another thread must not start a second pool.
static thread_local const ShaderSetup* decoder_setup;
void BindGeometryDecoder(const ShaderSetup& setup) {
    decoder_setup = &setup;
}
#endif

static bool CanDispatch([[maybe_unused]] const ShaderSetup& gs) {
#ifdef __ANDROID__
    return decoder_setup == &gs;
#else
    return !VideoCore::GPU::DecoderRequested();
#endif
}

bool TryParallelGeometry(const RegsInternal& regs, const VertexLoader& loader, const u8* indices,
                         AttributeBuffer& defaults, const ShaderEngine& engine,
                         const ShaderSetup& vs, ShaderSetup& gs, GeometryShaderUnit& unit,
                         GeometryPipeline& pipeline, TriangleClip& clip) {
    const auto& p = regs.pipeline;
    const u32 count = p.num_vertices;
    const u32 group = p.gs_config.fixed_vertex_num_minus_1 + 1;
    const u32 width = p.vs_outmap_total_minus_1_a + 1;
    const u32 start = p.gs_config.start_index;
    const u32 attributes = regs.rasterizer.vs_output_total;
    const u32 stride = width * group;
    if (count < 256 || count > MaxVertices || count % group || count / group < 96 ||
        p.gs_config.mode != PipelineRegs::GSMode::FixedPrimitive || p.variable_primitive ||
        regs.gs.input_to_uniform != 1 || width != p.gs_config.stride_minus_1 + 1 ||
        width > MaxAttributes || start + stride > gs.uniforms.f.size() ||
        std::popcount(u32(regs.vs.output_mask)) != int(width) || attributes > MaxAttributes ||
        !pipeline.IsEmpty() || !vs.cached_shader || !gs.cached_shader ||
        !CanDispatch(gs) || !GeometryChecks::BoundedProgram(gs)) {
        return false;
    }
    auto* pool = GetPool();
    if (!pool)
        return false;

    // Snapshot the IDs actually used. Strict increase proves the batch-local
    // FIFO would miss every lookup. Do not read the index buffer a second time.
    for (u32 i = 0; i < count; ++i) {
        u32 id = p.vertex_offset + i;
        if (indices) {
            if (p.index_array.format != 0) {
                u16 value;
                std::memcpy(&value, indices + 2 * i, sizeof(value));
                id = value;
            } else {
                id = indices[i];
            }
        }
        if (i && id <= pool->ids[i - 1])
            return false;
        pool->ids[i] = id;
    }

    const PAddr base = p.vertex_attributes.GetPhysicalBaseAddress();
    ShaderUnit shader;
    AttributeBuffer output;
    for (u32 i = 0; i < count; ++i) {
        AttributeBuffer input;
        loader.LoadVertex(base, i, pool->ids[i], input, defaults);
        shader.LoadInput(regs.vs, input);
        engine.Run(vs, shader);
        shader.WriteOutput(regs.vs, output);
        std::copy_n(output.begin(), width, pool->inputs.data() + i * width);
    }
    const auto edge = [groups = count / group](u32 chunk) {
        return groups * chunk / (Workers + 1);
    };
    u64 fpcr;
    asm volatile("mrs %0, fpcr" : "=r"(fpcr));
    for (u32 i = 0; i < Workers; ++i) {
        pool->workers[i].Start({&engine,
                                {pool->inputs.data(), count * width},
                                start,
                                stride,
                                attributes,
                                edge(i + 1),
                                edge(i + 2),
                                fpcr},
                               gs, unit);
    }

    // Only this thread advances the live pipeline. Each chunk starts and ends
    // at a group boundary, so the fixed primitive backend stays empty.
    const auto serial = [&](u32 chunk) {
        for (u32 i = edge(chunk) * group; i < edge(chunk + 1) * group; ++i) {
            std::copy_n(pool->inputs.data() + i * width, width, output.begin());
            pipeline.SubmitVertex(output);
        }
    };
    u32 joined = 0;
    SCOPE_EXIT({
        while (joined < Workers)
            pool->workers[joined++].Wait();
    });
    serial(0);
    for (auto& worker : pool->workers) {
        worker.Wait();
        ++joined;
        if (!worker.Commit(gs, unit, clip))
            serial(joined);
    }
    return true;
}
} // namespace Pica
