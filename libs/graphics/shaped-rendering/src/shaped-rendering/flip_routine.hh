#pragma once

#include <clean-core/container/span.hh>
#include <clean-core/error/optional.hh>
#include <shaped-graphics/fwd.hh>
#include <shaped-graphics/resource/buffer.hh>
#include <shaped-graphics/resource/texture.hh>
#include <shaped-graphics/routine/render_routine.hh>
#include <shaped-rendering/fwd.hh>
#include <typed-geometry/linalg/vec.hh>

/// What `flip_routine::execute` compares: a reference image and a test image of one size, as they are displayed.
struct sr::flip_input
{
    /// Float or normalized color textures with `texture` usage, of one size; their alpha is ignored.
    sg::texture_2d reference;
    sg::texture_2d test;
    /// Whether the texels the images load are sRGB-encoded, as an `rgba8_unorm` image of display bytes holds them;
    /// false where they load linear already, as an `_srgb` format decodes them.
    bool encoded = true;
    /// How many pixels a degree of the viewer's sight spans: the reference's default is a 0.7 m wide 3840-pixel display seen from 0.7 m.
    f32 pixels_per_degree = flip_pixels_per_degree(0.7f, 3840.f, 0.7f);
};

/// What a FLIP comparison records: the error of each pixel, and each row's error summed.
/// **Both are the frame's**, with `copy_src` usage, for the caller to read back in the same list: `cmd.download.data_from_buffer(row_sums)`.
struct sr::flip_result
{
    /// `r32_float`, of the images' size: each pixel's error, 0 where they look alike and 1 where they differ most.
    sg::texture_2d error;
    /// One per row of the images; `flip_routine::mean` turns them into the mean error.
    sg::buffer<f32> row_sums;
};

/// FLIP, the perceptual difference between a reference image and a test image as one flips between them
/// (Andersson et al. 2020): LDR-FLIP, computing what NVIDIA's reference implementation does, to within float rounding.
///
/// Each image is filtered by the eye's contrast sensitivity at the viewing distance `pixels_per_degree` gives and compared in color,
/// and its edges and points are compared apart, which raises the color error where they differ.
/// Four compute passes, its filters separable, plus a sum of each row; every read is clamped to the image's edge, as the reference's are.
/// It measures displayed images: HDR-FLIP, which brackets exposures of linear light, is a routine of its own still to write.
class sr::flip_routine : public sg::render_routine<flip_routine>
{
public:
    /// Records the comparison of `input`'s images; none while the shaders are still compiling, or after a compile that did not build.
    [[nodiscard]] static cc::optional<flip_result> execute(sg::command_list& cmd, flip_input const& input);

    /// The mean error over an image of `pixels` pixels, from its `row_sums` as `execute` records them.
    [[nodiscard]] static f64 mean(cc::span<f32 const> row_sums, i64 pixels);

protected:
    cc::shared_async<cc::unit> init(sg::routine_init_scope scope) override;

private:
    sg::binding_group_layout_handle _prepare_layout;
    sg::binding_group_layout_handle _horizontal_layout;
    sg::binding_group_layout_handle _vertical_layout;
    sg::binding_group_layout_handle _sum_layout;
    sg::async_compute_pipeline _prepare;
    sg::async_compute_pipeline _horizontal;
    sg::async_compute_pipeline _vertical;
    sg::async_compute_pipeline _sum;
};
