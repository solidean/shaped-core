#include "metal_draw_count.hh"

#include <clean-core/common/assert.hh>
#include <clean-core/math/bit.hh>
#include <clean-core/string/format.hh>
#include <shaped-graphics/backends/metal/metal_buffer.hh>
#include <shaped-graphics/backends/metal/metal_command_list.hh>
#include <shaped-graphics/backends/metal/metal_context.hh>
#include <shaped-graphics/backends/metal/metal_raster_pipeline.hh>
#include <shaped-graphics/backends/metal/metal_raster_state.hh> // primitive_type_of
#include <shaped-graphics/backends/metal/metal_residency.hh>
#include <shaped-graphics/command_list/raster.hh> // sg::draw_indexed_args

namespace sg::backend::metal
{
namespace
{
/// The fewest commands a pooled buffer holds, so small draws of varying counts share one size.
constexpr isize k_min_capacity = 64;

/// The most commands one holds; a draw of more records runs them in chunks of as many, each encoded over the last.
/// Metal keeps about 700 bytes a command, and `max_count` is often a worst case far above the count, so a buffer holding all of it
/// would take 700 MB for a million records that never draw.
constexpr isize k_max_capacity = 16384;
static_assert((k_max_capacity & (k_max_capacity - 1)) == 0, "a pooled buffer's capacity is a power of two");

/// What `sg_plan_draw_count` writes: each chunk's execution range, then each chunk's encoding draw.
constexpr isize k_range_stride = sizeof(MTL::IndirectCommandBufferExecutionRange);
constexpr isize k_chunk_draw_stride = sizeof(MTL::DrawPrimitivesIndirectArguments);
static_assert(k_range_stride == 8 && k_chunk_draw_stride == 16, "the encoder's source writes both as 32-bit fields");

/// What the encoding draw reads at the debug window's slot, which the draw restores before the commands run.
/// The MSL twin is `sg_draw_count_params` below, field for field.
struct encode_params
{
    u64 commands; // the indirect command buffer's gpuResourceID
    u64 args;     // the first record
    u64 count;    // the count
    u64 written;  // the execution range, the chunks' plan, or the records copied
    u64 indices;  // the bound index view
    u32 max_count;
    u32 index_is_32;
    u32 primitive; // an MTLPrimitiveType, which MSL's primitive_type numbers alike
    u32 capacity;  // the commands `commands` holds
};
static_assert(sizeof(encode_params) == 56);
static_assert(k_debug_window_buffer_index == 30, "the encoder's source names the debug window's slot");

/// Three vertex functions, rasterization off, the first two run one vertex a record.
/// `sg_encode_draw_count` writes each record's command and, where the buffer holds every record, the range at vertex 0.
/// A record with no index or no instance is reset rather than encoded, which draws nothing, as on every backend.
/// The base vertex crosses as `uint`, which wraps to the same vertex for a negative one.
/// `sg_copy_draw_count` copies the records the count runs and writes one drawing nothing in place of each of the rest.
/// `sg_plan_draw_count` runs one vertex a chunk of `capacity` records and writes the chunk's range and the draw encoding it,
/// both empty past the count.
constexpr char const* k_encoder_source = R"msl(
#include <metal_stdlib>
using namespace metal;

struct sg_draw_indexed_args
{
    uint index_count;
    uint instance_count;
    uint first_index;
    int vertex_offset;
    uint first_instance;
};

struct sg_draw_count_params
{
    command_buffer commands;
    device const sg_draw_indexed_args* args;
    device const uint* count;
    device uint* written;
    device const ushort* indices;
    uint max_count;
    uint index_is_32;
    uint primitive;
    uint capacity;
};

vertex void sg_encode_draw_count(constant sg_draw_count_params& p [[buffer(30)]], uint i [[vertex_id]])
{
    uint const n = min(p.count[0], p.max_count);
    if (i == 0 && p.max_count <= p.capacity)
    {
        p.written[0] = 0;
        p.written[1] = n;
    }
    if (i >= n)
        return;

    render_command command(p.commands, i % p.capacity);
    sg_draw_indexed_args const a = p.args[i];
    if (a.index_count == 0 || a.instance_count == 0)
    {
        command.reset();
        return;
    }
    primitive_type const type = primitive_type(p.primitive);
    if (p.index_is_32 != 0)
        command.draw_indexed_primitives(type, a.index_count, reinterpret_cast<device const uint*>(p.indices) + a.first_index,
                                        a.instance_count, uint(a.vertex_offset), a.first_instance);
    else
        command.draw_indexed_primitives(type, a.index_count, p.indices + a.first_index, a.instance_count,
                                        uint(a.vertex_offset), a.first_instance);
}

vertex void sg_copy_draw_count(constant sg_draw_count_params& p [[buffer(30)]], uint i [[vertex_id]])
{
    uint const n = min(p.count[0], p.max_count);
    device sg_draw_indexed_args* const copies = reinterpret_cast<device sg_draw_indexed_args*>(p.written);
    if (i < n)
        copies[i] = p.args[i];
    else if (i < p.max_count)
        copies[i] = sg_draw_indexed_args{0, 0, 0, 0, 0};
}

vertex void sg_plan_draw_count(constant sg_draw_count_params& p [[buffer(30)]], uint chunk [[vertex_id]])
{
    uint const chunks = (p.max_count + p.capacity - 1) / p.capacity;
    uint const n = min(p.count[0], p.max_count);
    uint const first = chunk * p.capacity;
    uint const held = n > first ? min(n - first, p.capacity) : 0;

    device uint* const range = p.written + 2 * chunk;
    range[0] = 0;
    range[1] = held;

    device uint* const draw = p.written + 2 * chunks + 4 * chunk;
    draw[0] = held;
    draw[1] = 1;
    draw[2] = first;
    draw[3] = 0;
}
)msl";
} // namespace

cc::result<MTL::RenderPipelineState*> metal_draw_count_system::encoder(MTL::Device* device,
                                                                       MTL4::Compiler* compiler,
                                                                       int sample_count,
                                                                       int view_count,
                                                                       metal_draw_count_stage stage)
{
    return _state.lock(
        [&](state& s) -> cc::result<MTL::RenderPipelineState*>
        {
            for (auto const& e : s.encoders)
                if (e.sample_count == sample_count && e.view_count == view_count && e.stage == stage)
                    return e.state;

            auto const scope = autorelease_scope();
            auto* const options = MTL::CompileOptions::alloc()->init();
            NS::Error* error = nullptr;
            auto* const library = device->newLibrary(ns_string(k_encoder_source), options, &error);
            options->release();
            if (library == nullptr)
                return metal_error(error, "the draw-count encoder did not compile");

            auto* const function = MTL4::LibraryFunctionDescriptor::alloc()->init();
            function->setLibrary(library);
            function->setName(ns_string(stage == metal_draw_count_stage::encode ? "sg_encode_draw_count"
                                        : stage == metal_draw_count_stage::copy ? "sg_copy_draw_count"
                                                                                : "sg_plan_draw_count"));

            // No attachment is named, which MTL4 leaves to the pass, and no primitive reaches the rasterizer.
            auto* const descriptor = MTL4::RenderPipelineDescriptor::alloc()->init();
            descriptor->setVertexFunctionDescriptor(function);
            descriptor->setRasterizationEnabled(false);
            descriptor->setInputPrimitiveTopology(MTL::PrimitiveTopologyClassPoint);
            descriptor->setRasterSampleCount(NS::UInteger(sample_count));
            if (view_count > 1)
                descriptor->setMaxVertexAmplificationCount(NS::UInteger(view_count));

            NS::Error* pipeline_error = nullptr;
            auto* state = static_cast<MTL::RenderPipelineState*>(nullptr);
            {
                auto const compile_guard = std::lock_guard(pipeline_compilation_lock());
                state = compiler->newRenderPipelineState(descriptor, nullptr, &pipeline_error);
            }
            descriptor->release();
            function->release();
            library->release();
            if (state == nullptr)
                return metal_error(pipeline_error, "the draw-count encoder's pipeline could not be built");

            s.encoders.push_back({.sample_count = sample_count, .view_count = view_count, .stage = stage, .state = state});
            return state;
        });
}

isize metal_draw_count_system::capacity_for(isize max_count)
{
    return isize(cc::bit_ceil(u64(cc::clamp(max_count, k_min_capacity, k_max_capacity))));
}

cc::result<metal_draw_count_lease> metal_draw_count_system::lease(MTL::Device* device,
                                                                  metal_residency_set& residency,
                                                                  isize max_count)
{
    CC_ASSERT(max_count > 0, "a lease holds at least one command");
    auto const capacity = capacity_for(max_count);

    auto pooled = _state.lock(
        [&](state& s) -> metal_draw_count_lease
        {
            for (auto i = isize(0); i < s.free.size(); ++i)
                if (s.free[i].capacity == capacity)
                {
                    auto const found = s.free[i];
                    s.free[i] = s.free.back();
                    s.free.remove_back();
                    return found;
                }
            return {};
        });
    if (pooled.commands != nullptr)
        return pooled;

    auto const scope = autorelease_scope();
    auto* const descriptor = MTL::IndirectCommandBufferDescriptor::alloc()->init();
    descriptor->setCommandTypes(MTL::IndirectCommandTypeDrawIndexed);
    // The pipeline and every buffer come from the encoder, the argument table included: a command sets neither.
    descriptor->setInheritPipelineState(true);
    descriptor->setInheritBuffers(true);
    descriptor->setMaxVertexBufferBindCount(0);
    descriptor->setMaxFragmentBufferBindCount(0);
    // a drawn pipeline may trace inline
    descriptor->setSupportRayTracing(true);
    auto* const commands = device->newIndirectCommandBuffer(descriptor, NS::UInteger(capacity), k_buffer_options);
    descriptor->release();
    if (commands == nullptr)
        return cc::error(cc::format("the metal device refused an indirect command buffer of {} commands", capacity));

    auto* const range
        = device->newBuffer(NS::UInteger(sizeof(MTL::IndirectCommandBufferExecutionRange)), k_buffer_options);
    if (range == nullptr)
    {
        commands->release();
        return cc::error("the metal device refused an indirect execution range");
    }
    commands->setLabel(ns_string("sg draw count"));
    range->setLabel(ns_string("sg draw count range"));
    residency.add(commands);
    residency.add(range);

    auto const made = metal_draw_count_lease{.commands = commands, .range = range, .capacity = capacity};
    _state.lock([&](state& s) { s.made.push_back(made); });
    return made;
}

void metal_draw_count_system::give_back(metal_draw_count_lease lease)
{
    _state.lock([&](state& s) { s.free.push_back(lease); });
}

void metal_draw_count_system::shutdown(metal_residency_set& residency)
{
    _state.lock(
        [&](state& s)
        {
            for (auto& e : s.encoders)
                e.state->release();
            for (auto const& made : s.made)
            {
                residency.remove(made.commands);
                residency.remove(made.range);
                made.commands->release();
                made.range->release();
            }
            s.encoders.clear();
            s.free.clear();
            s.made.clear();
        });
}

void metal_command_list::raster_draw_indexed_indirect_count(raw_buffer_handle const& args,
                                                            isize offset_in_bytes,
                                                            raw_buffer_handle const& count,
                                                            isize count_offset_in_bytes,
                                                            isize max_count)
{
    CC_ASSERT(in_rendering_scope(), "an indirect draw needs an open rendering scope");
    CC_ASSERT(_bound_raster != nullptr, "an indirect draw needs a bound raster pipeline");
    CC_ASSERT(_bound_index_buffer != nullptr, "an indirect indexed draw needs a bound index buffer");
    static_assert(sizeof(sg::draw_indexed_args) == 20, "the encoder reads a record as five 32-bit fields");

    auto const& info = _scope_info;
    auto const* const first_target = !info.color_targets.empty() ? info.color_targets[0].view.texture().get()
                                   : info.depth_stencil_target.has_value()
                                       ? info.depth_stencil_target.value().view.texture().get()
                                       : nullptr;
    auto const sample_count = first_target != nullptr ? first_target->sample_count() : 1;

    // A pipeline no indirect command buffer may run under draws every record instead, those past the count blanked.
    auto const into_commands = _bound_raster->runs_indirect_command_buffers();
    auto& counts = _metal_context.draw_counts();
    auto encoder = counts.encoder(_metal_context.device(), _metal_context.compiler(), sample_count, info.view_count,
                                  into_commands ? metal_draw_count_stage::encode : metal_draw_count_stage::copy);
    if (encoder.has_error())
    {
        _metal_context.report_feedback_error(sg::device_error_kind::creation_failed, encoder.error().to_string());
        return;
    }

    // The encoding draw reads both in the vertex stage, which is where `draw_indirect` lands on metal.
    declare_buffer(args, sg::pipeline_stage_flag::draw_indirect, sg::access_flag::indirect_read);
    declare_buffer(count, sg::pipeline_stage_flag::draw_indirect, sg::access_flag::indirect_read);
    declare_raster_draw(true);
    resume_render_encoder();

    auto lease = metal_draw_count_lease{};
    // whether a draw of this pass ran from the lease already, whose commands the encoding then overwrites
    auto is_reused = false;
    auto copies = raw_buffer_handle();
    auto written = u64(0);
    auto chunk_count = isize(1);
    if (into_commands)
    {
        is_reused = _encoder_draw_commands.capacity >= metal_draw_count_system::capacity_for(max_count);
        if (!is_reused)
        {
            auto leased = counts.lease(_metal_context.device(), _metal_context.residency(), max_count);
            if (leased.has_error())
            {
                _metal_context.report_feedback_error(sg::device_error_kind::creation_failed, leased.error().to_string());
                return;
            }
            _encoder_draw_commands = leased.value();
            _metal_context.epochs().defer([&counts, given = leased.value()] { counts.give_back(given); });
        }
        lease = _encoder_draw_commands;
        written = lease.range->gpuAddress();
        chunk_count = (max_count + lease.capacity - 1) / lease.capacity;
    }
    else
    {
        copies = _metal_context.transient.create_raw_buffer(
            max_count * isize(sizeof(sg::draw_indexed_args)),
            sg::buffer_usage::readwrite_buffer | sg::buffer_usage::indirect_command_buffer);
        written = static_cast<metal_buffer const&>(*copies).gpu_address();
    }

    // More records than the buffer holds run in chunks, whose ranges and encoding draws the GPU plans from the count,
    // so a chunk past it encodes and draws nothing.
    auto planner = static_cast<MTL::RenderPipelineState*>(nullptr);
    auto plan = raw_buffer_handle();
    if (chunk_count > 1)
    {
        auto planning = counts.encoder(_metal_context.device(), _metal_context.compiler(), sample_count,
                                       info.view_count, metal_draw_count_stage::plan);
        if (planning.has_error())
        {
            _metal_context.report_feedback_error(sg::device_error_kind::creation_failed, planning.error().to_string());
            return;
        }
        planner = planning.value();
        plan = _metal_context.transient.create_raw_buffer(
            chunk_count * (k_range_stride + k_chunk_draw_stride),
            sg::buffer_usage::readwrite_buffer | sg::buffer_usage::indirect_command_buffer);
        written = static_cast<metal_buffer const&>(*plan).gpu_address();
    }

    auto const params = encode_params{
        .commands = lease.commands != nullptr ? lease.commands->gpuResourceID()._impl : u64(0),
        .args = static_cast<metal_buffer const&>(*args).gpu_address() + u64(offset_in_bytes),
        .count = static_cast<metal_buffer const&>(*count).gpu_address() + u64(count_offset_in_bytes),
        .written = written,
        .indices = _index_address,
        .max_count = u32(max_count),
        .index_is_32 = _index_format == sg::index_format::uint32 ? 1u : 0u,
        .primitive = u32(primitive_type_of(_bound_raster->topology())),
        .capacity = u32(lease.capacity),
    };
    auto const staging = _metal_context.upload_ring().reserve(isize(sizeof(params)));
    if (!staging.is_valid())
    {
        _metal_context.report_feedback_error(sg::device_error_kind::creation_failed,
                                             "an indirect draw count could not be staged: the metal device refused a "
                                             "one-off staging buffer");
        return;
    }
    adopt_overflow_staging(staging);
    cc::memcpy(staging.bytes().data(), &params, sizeof(params));

    // **The encoding is a draw in this pass, not a dispatch before it**, so the scope is not split.
    // It borrows the debug window's slot, given back before the draws inherit the table.
    auto* const table = argument_table();
    auto const bind_params = [&]
    { table->setAddress(staging.buffer->gpuAddress() + u64(staging.offset), NS::UInteger(k_debug_window_buffer_index)); };
    // What one of these draws' vertex stage wrote is read where the next draw starts, which no barrier here orders otherwise:
    // without it, the draws read the commands or records of the call before.
    auto const order_vertex_stages = [&]
    {
        _render_encoder->barrierAfterEncoderStages(MTL::StageVertex, k_render_encoder_destination_stages,
                                                   MTL4::VisibilityOptionDevice);
    };

    bind_params();
    if (planner != nullptr)
    {
        _render_encoder->setRenderPipelineState(planner);
        _render_encoder->drawPrimitives(MTL::PrimitiveTypePoint, NS::UInteger(0), NS::UInteger(chunk_count),
                                        NS::UInteger(1), NS::UInteger(0));
        for (auto c = isize(0); c < chunk_count; ++c)
        {
            // It orders the plan before the first chunk reads it, and the commands the vertex stage read last,
            // an earlier chunk's or an earlier draw's, before this chunk is encoded over them.
            order_vertex_stages();
            bind_params();
            _render_encoder->setRenderPipelineState(encoder.value());
            _render_encoder->drawPrimitives(
                MTL::PrimitiveTypePoint,
                MTL::GPUAddress(written + u64(chunk_count * k_range_stride + c * k_chunk_draw_stride)));
            order_vertex_stages();
            _render_encoder->setRenderPipelineState(_bound_raster->state());
            bind_debug_window(_bound_raster->footprint());
            _render_encoder->executeCommandsInBuffer(lease.commands, MTL::GPUAddress(written + u64(c * k_range_stride)));
            ++_draws_in_render_encoder;
        }
        return;
    }

    if (is_reused)
        order_vertex_stages();
    _render_encoder->setRenderPipelineState(encoder.value());
    _render_encoder->drawPrimitives(MTL::PrimitiveTypePoint, NS::UInteger(0), NS::UInteger(max_count), NS::UInteger(1),
                                    NS::UInteger(0));
    order_vertex_stages();

    _render_encoder->setRenderPipelineState(_bound_raster->state());
    bind_debug_window(_bound_raster->footprint());
    if (into_commands)
    {
        _render_encoder->executeCommandsInBuffer(lease.commands, MTL::GPUAddress(written));
        ++_draws_in_render_encoder;
        return;
    }
    // one draw a record, as `raster_draw_indexed_indirect` does
    auto const stride = u64(sizeof(sg::draw_indexed_args));
    for (auto i = isize(0); i < max_count; ++i)
    {
        _render_encoder->drawIndexedPrimitives(
            primitive_type_of(_bound_raster->topology()), index_type_of(_index_format), MTL::GPUAddress(_index_address),
            NS::UInteger(_index_size_in_bytes), MTL::GPUAddress(written + u64(i) * stride));
        ++_draws_in_render_encoder;
    }
}
} // namespace sg::backend::metal
