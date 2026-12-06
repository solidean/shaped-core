#pragma once

#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/error/optional.hh>
#include <shaped-graphics/binding/sampler.hh>
#include <shaped-graphics/fwd.hh>
#include <shaped-graphics/raytracing/micromap.hh>
#include <shaped-graphics/resource/buffer.hh>
#include <shaped-graphics/resource/texture.hh>
#include <shaped-graphics/routine/render_routine.hh>
#include <shaped-rendering/fwd.hh>
#include <typed-geometry/linalg/vec.hh>

/// What `micromap_bake_routine::execute` bakes: a triangle mesh's texture coordinates, and the texture whose channel is its opacity.
struct sr::micromap_bake_input
{
    cc::span<tg::vec2f const> uvs;
    /// Three per triangle, into `uvs`.
    cc::span<u32 const> indices;

    /// A float or normalized color texture with `texture` usage, whose mip 0 the trace samples.
    sg::texture_2d opacity;
    /// The component that is opacity, 0 to 3.
    int channel = 3;
    /// `component * scale + bias` is what the cutoff compares, so a texture that stores transparency bakes with -1 and 1.
    f32 scale = 1.0f;
    f32 bias = 0.0f;
    /// At or above it a texel is opaque, as the shader's own test decides.
    f32 cutoff = 0.5f;

    /// How the trace's sampler addresses coordinates outside 0 to 1 and filters, which decide what a lookup reads.
    /// A nearest lookup reads fewer texels than a linear one, so fewer micro-triangles near an edge stay unknown.
    sg::sampler_address_mode address_u = sg::sampler_address_mode::repeat;
    sg::sampler_address_mode address_v = sg::sampler_address_mode::repeat;
    sg::sampler_filter filter = sg::sampler_filter::linear;
    /// The finest subdivision a triangle gets, whatever its texel area asks.
    int max_level = 6;
};

/// What a bake hands `cmd.raytracing.build_micromap` and the `blas_triangles` that names it.
/// The states are written on the GPU by the dispatch that made them, which the build is ordered after.
/// **Every buffer is transient**: build the micromap and the BLAS in the epoch of the bake; a later build reads freed memory.
struct sr::micromap_bake
{
    sg::micromap_triangles triangles;
    /// One `u32` map index per triangle, `blas_triangles::micromap_indices`, with `accel_structure_build_input` usage.
    sg::raw_buffer_handle indices;
};

/// What `micromap_bake_routine::execute_to_host` records: each triangle's map, and the buffer its states land in for the host to read.
struct sr::micromap_host_bake
{
    /// One per triangle, in `micromap_bake_input::indices`' order: its subdivision level, and where its states start in `states`.
    cc::vector<sg::micromap_descriptor> descriptors;
    /// The states, 16 micro-triangles of 2 bits a word as both APIs pack them, written by the bake's dispatch;
    /// it has `copy_src` usage, so `ctx.download.bytes_from_buffer` reads it back, ordered after the dispatch.
    sg::buffer<u32> states;
};

/// Bakes 4-state opacity micromaps from a texture: one map per triangle, about one micro-triangle per texel it covers.
///
/// A micro-triangle is opaque only where every texel a lookup inside it reads passes the cutoff, and transparent only
/// where none does, so a trace that keeps 4-state decides exactly as its any-hit shader would.
/// Every other micro-triangle is unknown, with the side of the cutoff its centre is on as a 2-state ray's guess.
/// The extremes come from a min/max pyramid of the channel, read where a micro-triangle spans at most 4 texels.
///
/// Levels and the layout are decided on the host, since both APIs size a build from them before it runs.
/// See libs/graphics/shaped-graphics/docs/issues/feat-sg-opacity-micromaps.md.
class sr::micromap_bake_routine : public sg::render_routine<micromap_bake_routine>
{
public:
    /// Records the bake; none while the shaders are still compiling, or after a compile that did not build, which init logged.
    /// The context must support `sg::feature::opacity_micromap`, and `input.indices` must hold whole triangles.
    [[nodiscard]] static cc::optional<micromap_bake> execute(sg::command_list& cmd, micromap_bake_input const& input);

    /// Records the same bake for the host to read back rather than to build: what an offline baker of micromaps stores.
    /// **No `sg::feature::opacity_micromap` is needed**, since nothing is built; the states buffer is persistent.
    /// None while the shaders are still compiling, as `execute`.
    [[nodiscard]] static cc::optional<micromap_host_bake> execute_to_host(sg::command_list& cmd,
                                                                          micromap_bake_input const& input);

    /// The subdivision level a triangle gets: about one micro-triangle per texel of its area, from 0 to `max_level`.
    [[nodiscard]] static int level_for(tg::vec2f a, tg::vec2f b, tg::vec2f c, int width, int height, int max_level);

protected:
    cc::shared_async<cc::unit> init(sg::routine_init_scope scope) override;

private:
    struct recorded;
    [[nodiscard]] static cc::optional<recorded> record(sg::command_list& cmd,
                                                       micromap_bake_input const& input,
                                                       bool to_host);

    sg::binding_group_layout_handle _seed_layout;
    sg::binding_group_layout_handle _reduce_layout;
    sg::binding_group_layout_handle _classify_layout;
    sg::async_compute_pipeline _seed;
    sg::async_compute_pipeline _reduce;
    sg::async_compute_pipeline _classify;
};
