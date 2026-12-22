#pragma once

#include <clean-core/common/assert.hh>
#include <clean-core/common/utility.hh> // cc::move, cc::start_end
#include <clean-core/error/optional.hh> // cc::optional (try_from_raw)
#include <shaped-graphics/fwd.hh>
#include <shaped-graphics/resource/raw_texture.hh>
#include <shaped-graphics/resource/texture_traits.hh> // texture_traits<…> + the view-factory parameter bags
#include <shaped-graphics/resource/views.hh>

namespace sg
{
template <class Traits>
class texture;
} // namespace sg

/// A strongly-typed view onto a raw_texture whose shape is fixed at compile time by `Traits`, a `texture_traits`.
/// Shape-specific accessors are gated by `requires`, so `depth()` exists only on 3D textures and misuse is a compile error.
/// `raw()` reaches the underlying resource for the general API.
/// A value type, so copying is a cheap handle copy.
/// Prefer the typedefs — `texture_2d`, `texture_cube_array`, … — over spelling `Traits` out.
template <class Traits>
class sg::texture
{
public:
    // Compile-time shape, mirrored from Traits for convenient introspection.
    static constexpr texture_dimension dimension = Traits::dimension;
    static constexpr bool is_array = Traits::is_array;
    static constexpr bool is_cube = Traits::is_cube;
    static constexpr bool is_multisampled = Traits::is_multisampled;

    // The parameter bag each view factory takes, surfaced for call sites and introspection.
    using texture_params = typename Traits::texture_params;
    using image_params = typename Traits::image_params;
    using texture_2d_params = typename Traits::texture_2d_params;
    using texture_1d_params = typename Traits::texture_1d_params;
    using texture_cube_params = typename Traits::texture_cube_params;
    using texture_2d_array_params = typename Traits::texture_2d_array_params;
    using image_2d_params = typename Traits::image_2d_params;
    using image_1d_params = typename Traits::image_1d_params;
    using render_target_params = typename Traits::render_target_params;
    using render_target_2d_params = typename Traits::render_target_2d_params;
    using depth_stencil_params = typename Traits::depth_stencil_params;
    using depth_stencil_2d_params = typename Traits::depth_stencil_2d_params;

    texture() = default;

    // -- Wrapping a raw_texture, over the shape relationship.
    //    `from_raw` requires the runtime shape to match `Traits` and asserts it; `try_from_raw` is the checked twin.
    //    Both require a non-null handle, since null is a contract bug rather than a runtime failure.

    /// Wrap a raw_texture whose runtime shape matches `Traits` (see texture_traits::matches).
    [[nodiscard]] static texture from_raw(raw_texture_handle raw)
    {
        CC_ASSERT(raw != nullptr, "texture<Traits> wraps a non-null raw_texture");
        CC_ASSERT(Traits::matches(raw->description()), "raw_texture shape does not match texture<Traits>");
        return texture(cc::move(raw));
    }

    /// Checked from_raw — nullopt when the runtime shape does not match `Traits`.
    [[nodiscard]] static cc::optional<texture> try_from_raw(raw_texture_handle raw)
    {
        CC_ASSERT(raw != nullptr, "texture<Traits> wraps a non-null raw_texture");
        if (!Traits::matches(raw->description()))
            return {};
        return texture(cc::move(raw));
    }

    /// The underlying raw resource, never null unless default-constructed.
    /// Use it to reach the general API; there is no implicit conversion to `raw_texture_handle`.
    [[nodiscard]] raw_texture_handle const& raw() const { return _raw; }

    // Always-available runtime queries.
    [[nodiscard]] pixel_format format() const { return _raw->format(); }
    [[nodiscard]] int mip_levels() const { return _raw->mip_levels(); }
    [[nodiscard]] int width() const { return _raw->width(); }

    /// Names the texture in debuggers and capture tools; see raw_texture::set_debug_name.
    void set_debug_name(cc::string_view name) const { _raw->set_debug_name(name); }

    // Shape-gated queries — present only where the shape has that axis.
    [[nodiscard]] int height() const
        requires(Traits::dimension != texture_dimension::d1)
    {
        return _raw->height();
    }
    [[nodiscard]] int depth() const
        requires(Traits::dimension == texture_dimension::d3)
    {
        return _raw->depth();
    }
    [[nodiscard]] int array_layers() const
        requires(Traits::is_array)
    {
        return _raw->array_layers();
    }
    [[nodiscard]] int sample_count() const
        requires(Traits::is_multisampled)
    {
        return _raw->sample_count();
    }

    // Shader-facing views — libs/graphics/shaped-graphics/docs/concepts/views.md has the factory surface in full.
    // `as_texture_view` / `as_image_view<Format>` are the natural views, in the texture's own dimension.
    // Every image factory has an `as_any_image…` twin for a format known only at runtime, which returns the kind-erased `any_texture_view`.
    // The `_2d` / `_1d` / `cube` variants reinterpret one slice, face or cube as a lower dimension.
    // Each takes the shape-specific parameter bag its `*_params` typedef above names, and asserts the matching texture_usage.

    /// Sampled (SRV) view over the whole texture in its natural dimension.
    [[nodiscard]] auto as_texture_view(texture_params const& params = {}) const
    {
        return _make_texture<_texture_whole_dim()>(_natural_array_range(params), _mips(params));
    }

    /// Sampled view of one array slice, bound as a Texture2D (or Texture2DMS).
    /// Only on 2D array or cube shapes.
    [[nodiscard]] auto as_texture_2d_view(texture_2d_params const& params = {}) const
        requires(Traits::dimension == texture_dimension::d2 && (Traits::is_array || Traits::is_cube))
    {
        constexpr auto dim = Traits::is_multisampled ? texture_view_dimension::tex_2d_ms : texture_view_dimension::tex_2d;
        return _make_texture<dim>(_single(_pick_slice(params)), _mips(params));
    }

    /// Sampled view of one array slice, bound as a Texture1D.
    /// Only on 1D array textures.
    [[nodiscard]] auto as_texture_1d_view(texture_1d_params const& params = {}) const
        requires(Traits::dimension == texture_dimension::d1 && Traits::is_array)
    {
        return _make_texture<texture_view_dimension::tex_1d>(_single(_pick_slice(params)), _mips(params));
    }

    /// Sampled view of one cube (all 6 faces) of a cube array, bound as a TextureCube.
    /// Only on cube arrays.
    [[nodiscard]] auto as_texture_cube_view(texture_cube_params const& params = {}) const
        requires(Traits::is_cube && Traits::is_array && !Traits::is_multisampled)
    {
        CC_ASSERT(params.cube >= 0 && params.cube < _raw->array_layers(), "cube index out of range");
        return _make_texture<texture_view_dimension::cube>(
            {.start = isize(params.cube) * 6, .end = isize(params.cube) * 6 + 6}, _mips(params));
    }

    /// Sampled view of a cube's faces as a plain Texture2DArray — all faces, or a slice sub-range.
    /// Only on cubes, as the alternative to the natural TextureCube view.
    [[nodiscard]] auto as_texture_2d_array_view(texture_2d_array_params const& params = {}) const
        requires(Traits::is_cube && !Traits::is_multisampled)
    {
        return _make_texture<texture_view_dimension::tex_2d_array>(_natural_array_range(params), _mips(params));
    }

    /// Image (UAV) view over the whole texture at one mip level, of texel format `Format`.
    /// The texture's format must be `Format`; `as_any_image_view` is the twin for a format known only at runtime.
    /// Not on multisampled textures.
    template <pixel_format Format>
    [[nodiscard]] auto as_image_view(image_params const& params = {}) const
        requires(!Traits::is_multisampled)
    {
        return as_any_image_view(params).template as_image<Format>();
    }
    [[nodiscard]] auto as_any_image_view(image_params const& params = {}) const
        requires(!Traits::is_multisampled)
    {
        return _make_image<_image_whole_dim()>(_natural_array_range(params), params.mip, _depth_slices(params));
    }

    /// Image view of one array slice / cube face, bound as a Texture2D.
    /// Only on non-MS 2D array shapes.
    template <pixel_format Format>
    [[nodiscard]] auto as_image_2d_view(image_2d_params const& params = {}) const
        requires(!Traits::is_multisampled && Traits::dimension == texture_dimension::d2
                 && (Traits::is_array || Traits::is_cube))
    {
        return as_any_image_2d_view(params).template as_image<Format>();
    }
    [[nodiscard]] auto as_any_image_2d_view(image_2d_params const& params = {}) const
        requires(!Traits::is_multisampled && Traits::dimension == texture_dimension::d2
                 && (Traits::is_array || Traits::is_cube))
    {
        return _make_image<texture_view_dimension::tex_2d>(_single(_pick_slice(params)), params.mip,
                                                           _whole_depth_slice_range());
    }

    /// Image view of one array slice, bound as a Texture1D.
    /// Only on non-MS 1D array textures.
    template <pixel_format Format>
    [[nodiscard]] auto as_image_1d_view(image_1d_params const& params = {}) const
        requires(!Traits::is_multisampled && Traits::dimension == texture_dimension::d1 && Traits::is_array)
    {
        return as_any_image_1d_view(params).template as_image<Format>();
    }
    [[nodiscard]] auto as_any_image_1d_view(image_1d_params const& params = {}) const
        requires(!Traits::is_multisampled && Traits::dimension == texture_dimension::d1 && Traits::is_array)
    {
        return _make_image<texture_view_dimension::tex_1d>(_single(_pick_slice(params)), params.mip,
                                                           _whole_depth_slice_range());
    }

    // Render-target / depth-stencil views — bind the texture as a graphics-pipeline color or depth-stencil target.
    // Not shader-facing, so they do not erase to raw_view.
    // 2D-shaped only, over one mip level plus a slice range, and MSAA is allowed.
    // The format must be renderable (RTV) or a depth format (DSV), which the factories assert.

    /// Render-target view over the whole texture at one mip.
    /// Only on 2D-shaped textures.
    [[nodiscard]] render_target_view as_render_target_view(render_target_params const& params = {}) const
        requires(Traits::dimension == texture_dimension::d2)
    {
        return _make_render_target(_target_view_whole_dim(), _natural_array_range(params), params.mip);
    }

    /// Render-target view of one array slice / cube face, bound as a Texture2D.
    /// Only on 2D array / cube shapes.
    [[nodiscard]] render_target_view as_render_target_2d_view(render_target_2d_params const& params = {}) const
        requires(Traits::dimension == texture_dimension::d2 && (Traits::is_array || Traits::is_cube))
    {
        auto const dim = Traits::is_multisampled ? texture_view_dimension::tex_2d_ms : texture_view_dimension::tex_2d;
        return _make_render_target(dim, _single(_pick_slice(params)), params.mip);
    }

    /// Depth-stencil view over the whole texture at one mip.
    /// Only on 2D-shaped textures.
    [[nodiscard]] depth_stencil_view as_depth_stencil_view(depth_stencil_params const& params = {}) const
        requires(Traits::dimension == texture_dimension::d2)
    {
        return _make_depth_stencil(_target_view_whole_dim(), _natural_array_range(params), params.mip);
    }

    /// Depth-stencil view of one array slice / cube face, bound as a Texture2D.
    /// Only on 2D array / cube shapes.
    [[nodiscard]] depth_stencil_view as_depth_stencil_2d_view(depth_stencil_2d_params const& params = {}) const
        requires(Traits::dimension == texture_dimension::d2 && (Traits::is_array || Traits::is_cube))
    {
        auto const dim = Traits::is_multisampled ? texture_view_dimension::tex_2d_ms : texture_view_dimension::tex_2d;
        return _make_depth_stencil(dim, _single(_pick_slice(params)), params.mip);
    }

private:
    // -- Dimension mapping (compile-time from the shape). --

    // The dimension a whole-texture texture view binds as.
    [[nodiscard]] static constexpr texture_view_dimension _texture_whole_dim()
    {
        using d = texture_view_dimension;
        if constexpr (Traits::dimension == texture_dimension::d1)
            return Traits::is_array ? d::tex_1d_array : d::tex_1d;
        else if constexpr (Traits::dimension == texture_dimension::d3)
            return d::tex_3d;
        else if constexpr (Traits::is_multisampled) // d2, no TextureCubeMS: a cube samples as a 2D-MS array
            return (Traits::is_array || Traits::is_cube) ? d::tex_2d_ms_array : d::tex_2d_ms;
        else if constexpr (Traits::is_cube)
            return Traits::is_array ? d::cube_array : d::cube;
        else
            return Traits::is_array ? d::tex_2d_array : d::tex_2d;
    }

    // The dimension a whole-texture image view binds as: no cube / no MSAA — a cube binds as a 2D-array image.
    [[nodiscard]] static constexpr texture_view_dimension _image_whole_dim()
    {
        using d = texture_view_dimension;
        if constexpr (Traits::dimension == texture_dimension::d1)
            return Traits::is_array ? d::tex_1d_array : d::tex_1d;
        else if constexpr (Traits::dimension == texture_dimension::d3)
            return d::tex_3d;
        else // d2, incl. cube (a 2D array of 6 faces)
            return (Traits::is_array || Traits::is_cube) ? d::tex_2d_array : d::tex_2d;
    }

    // The dimension a whole-texture render-target / depth-stencil view binds as: 2D only, with a cube rendering as a 2D array.
    // MSAA is allowed, unlike an image.
    // Only instantiated on d2 shapes, since the factories are d2-gated.
    [[nodiscard]] static constexpr texture_view_dimension _target_view_whole_dim()
    {
        using d = texture_view_dimension;
        if constexpr (Traits::is_multisampled)
            return (Traits::is_array || Traits::is_cube) ? d::tex_2d_ms_array : d::tex_2d_ms;
        else
            return (Traits::is_array || Traits::is_cube) ? d::tex_2d_array : d::tex_2d;
    }

    // -- Range resolution from parameter bags (fields are detected structurally). --

    // The whole array-slice count in slice units (a cube is 6 slices per cube).
    [[nodiscard]] int _whole_slice_count() const { return _raw->array_layers() * (Traits::is_cube ? 6 : 1); }
    [[nodiscard]] cc::start_end _whole_array_range() const { return {.start = 0, .end = _whole_slice_count()}; }
    [[nodiscard]] cc::start_end _whole_depth_slice_range() const
    {
        if constexpr (Traits::dimension == texture_dimension::d3)
            return {.start = 0, .end = _raw->depth()};
        else
            return {.start = 0, .end = 0};
    }

    // Resolve a view_range against an axis total (count < 0 = to the end), bounds-checked.
    [[nodiscard]] cc::start_end _resolve(view_range sel, int total) const
    {
        CC_ASSERT(sel.start >= 0 && sel.start < total, "view range start out of range");
        int const end = sel.count < 0 ? total : sel.start + sel.count;
        CC_ASSERT(end > sel.start && end <= total, "view range out of range");
        return {.start = sel.start, .end = end};
    }
    // A single array slice, bounds-checked against the whole array range.
    [[nodiscard]] cc::start_end _single(int slice) const
    {
        CC_ASSERT(slice >= 0 && slice < _whole_slice_count(), "array slice out of range");
        return {.start = slice, .end = slice + 1};
    }

    // The mip range a params bag selects: `p.mips` if present, else the whole range.
    // MSAA has one mip.
    template <class P>
    [[nodiscard]] cc::start_end _mips(P const& p) const
    {
        if constexpr (requires { p.mips; })
            return _resolve(p.mips, _raw->mip_levels());
        else
            return {.start = 0, .end = _raw->mip_levels()};
    }
    // The natural-view array range a params bag selects (cubes in cube units, slices in slice units).
    template <class P>
    [[nodiscard]] cc::start_end _natural_array_range(P const& p) const
    {
        if constexpr (requires { p.cubes; })
        {
            auto const c = _resolve(p.cubes, _raw->array_layers());
            return {.start = c.start * 6, .end = c.end * 6};
        }
        else if constexpr (requires { p.slices; })
            return _resolve(p.slices, _whole_slice_count());
        else
            return _whole_array_range();
    }
    // The depth (W/Z) slice range a 3D image params bag selects, else the whole depth.
    template <class P>
    [[nodiscard]] cc::start_end _depth_slices(P const& p) const
    {
        if constexpr (requires { p.depth_slices; })
            return _resolve(p.depth_slices, _raw->depth());
        else
            return _whole_depth_slice_range();
    }
    // The single slice a reinterpret params bag names: a plain slice, a cube face, or (cube, face).
    template <class P>
    [[nodiscard]] int _pick_slice(P const& p) const
    {
        if constexpr (requires { p.cube; })
        {
            CC_ASSERT(p.cube >= 0 && p.cube < _raw->array_layers(), "cube index out of range");
            CC_ASSERT(p.face >= 0 && p.face < 6, "cube face index out of range");
            return p.cube * 6 + p.face;
        }
        else if constexpr (requires { p.face; })
        {
            CC_ASSERT(p.face >= 0 && p.face < 6, "cube face index out of range");
            return p.face;
        }
        else
            return p.slice;
    }

    // -- View assembly (assert usage, fill the subresource range). --

    // The shader-facing view dimension is compile-time, constexpr from Traits, so it becomes the view's `Traits` type parameter here rather than a runtime field.
    template <texture_view_dimension Dim>
    [[nodiscard]] texture_view<texture_view_traits<Dim>> _make_texture(cc::start_end array_range,
                                                                       cc::start_end mip_range) const
    {
        CC_ASSERT(_raw->usage().has(texture_usage::texture), "texture lacks texture usage");
        subresource_range r;
        r.mip_range = mip_range;
        r.array_range = array_range;
        r.aspect_range = {.start = 0, .end = format_aspect_count(_raw->format())};
        return texture_view<texture_view_traits<Dim>>{.texture = _raw, .format = _raw->format(), .range = r};
    }

    template <texture_view_dimension Dim>
    [[nodiscard]] any_texture_view<texture_view_traits<Dim>> _make_image(cc::start_end array_range,
                                                                         int mip,
                                                                         cc::start_end depth_slice_range) const
    {
        CC_ASSERT(_raw->usage().has(texture_usage::image), "texture lacks image usage");
        CC_ASSERT(mip >= 0 && mip < _raw->mip_levels(), "image view mip level out of range");
        subresource_range r;
        r.mip_range = {.start = mip, .end = mip + 1}; // a UAV targets a single mip level
        r.array_range = array_range;
        r.aspect_range = {.start = 0, .end = format_aspect_count(_raw->format())};
        return any_texture_view<texture_view_traits<Dim>>(raw_texture_view{.bound_as = view_class::image,
                                                                           .texture = _raw,
                                                                           .view_dimension = Dim,
                                                                           .format = _raw->format(),
                                                                           .range = r,
                                                                           .depth_slice_range = depth_slice_range});
    }

    [[nodiscard]] render_target_view _make_render_target(texture_view_dimension dim, cc::start_end array_range, int mip) const
    {
        CC_ASSERT(_raw->usage().has(texture_usage::render_target), "texture lacks render_target usage");
        CC_ASSERT(is_render_target_format(_raw->format()), "texture format is not a renderable color format");
        CC_ASSERT(mip >= 0 && mip < _raw->mip_levels(), "render-target view mip level out of range");
        subresource_range r;
        r.mip_range = {.start = mip, .end = mip + 1}; // a render-target view targets a single mip level
        r.array_range = array_range;
        r.aspect_range = {.start = 0, .end = format_aspect_count(_raw->format())};
        return render_target_view{_raw, dim, _raw->format(), r};
    }

    [[nodiscard]] depth_stencil_view _make_depth_stencil(texture_view_dimension dim, cc::start_end array_range, int mip) const
    {
        CC_ASSERT(_raw->usage().has(texture_usage::depth_stencil), "texture lacks depth_stencil usage");
        CC_ASSERT(is_depth_format(_raw->format()), "texture format is not a depth / depth-stencil format");
        CC_ASSERT(mip >= 0 && mip < _raw->mip_levels(), "depth-stencil view mip level out of range");
        subresource_range r;
        r.mip_range = {.start = mip, .end = mip + 1}; // a depth-stencil view targets a single mip level
        r.array_range = array_range;
        r.aspect_range = {.start = 0, .end = format_aspect_count(_raw->format())};
        return depth_stencil_view{_raw, dim, _raw->format(), r};
    }

    // Non-null / shape match are checked by the from_raw / try_from_raw factories before this runs.
    explicit texture(raw_texture_handle raw) : _raw(cc::move(raw)) {}

    raw_texture_handle _raw = nullptr;
};

namespace sg
{

// Shape typedefs — the ergonomic names.
// Anything not spelled out is defaulted: non-array, non-cube, single-sampled.
using texture_1d = texture<texture_traits<texture_dimension::d1>>;
using texture_2d = texture<texture_traits<texture_dimension::d2>>;
using texture_3d = texture<texture_traits<texture_dimension::d3>>;
using texture_cube = texture<texture_traits<texture_dimension::d2, /*array*/ false, /*cube*/ true>>;

using texture_1d_array = texture<texture_traits<texture_dimension::d1, true>>;
using texture_2d_array = texture<texture_traits<texture_dimension::d2, true>>;
using texture_cube_array = texture<texture_traits<texture_dimension::d2, true, true>>;

using texture_2d_ms = texture<texture_traits<texture_dimension::d2, false, false, true>>;
using texture_2d_array_ms = texture<texture_traits<texture_dimension::d2, true, false, true>>;
using texture_cube_ms = texture<texture_traits<texture_dimension::d2, false, true, true>>;
using texture_cube_array_ms = texture<texture_traits<texture_dimension::d2, true, true, true>>;

// raw_texture -> texture<Traits>, declared on raw_texture and defined here where the wrapper and typedefs are complete.
// Thin wrappers over from_raw / try_from_raw, so a handle re-types with `raw->as_texture_2d()`.
inline auto raw_texture::as_texture_1d() const
{
    return texture_1d::from_raw(shared_from_this());
}
inline auto raw_texture::try_as_texture_1d() const
{
    return texture_1d::try_from_raw(shared_from_this());
}
inline auto raw_texture::as_texture_2d() const
{
    return texture_2d::from_raw(shared_from_this());
}
inline auto raw_texture::try_as_texture_2d() const
{
    return texture_2d::try_from_raw(shared_from_this());
}
inline auto raw_texture::as_texture_3d() const
{
    return texture_3d::from_raw(shared_from_this());
}
inline auto raw_texture::try_as_texture_3d() const
{
    return texture_3d::try_from_raw(shared_from_this());
}
inline auto raw_texture::as_texture_cube() const
{
    return texture_cube::from_raw(shared_from_this());
}
inline auto raw_texture::try_as_texture_cube() const
{
    return texture_cube::try_from_raw(shared_from_this());
}
inline auto raw_texture::as_texture_1d_array() const
{
    return texture_1d_array::from_raw(shared_from_this());
}
inline auto raw_texture::try_as_texture_1d_array() const
{
    return texture_1d_array::try_from_raw(shared_from_this());
}
inline auto raw_texture::as_texture_2d_array() const
{
    return texture_2d_array::from_raw(shared_from_this());
}
inline auto raw_texture::try_as_texture_2d_array() const
{
    return texture_2d_array::try_from_raw(shared_from_this());
}
inline auto raw_texture::as_texture_cube_array() const
{
    return texture_cube_array::from_raw(shared_from_this());
}
inline auto raw_texture::try_as_texture_cube_array() const
{
    return texture_cube_array::try_from_raw(shared_from_this());
}
inline auto raw_texture::as_texture_2d_ms() const
{
    return texture_2d_ms::from_raw(shared_from_this());
}
inline auto raw_texture::try_as_texture_2d_ms() const
{
    return texture_2d_ms::try_from_raw(shared_from_this());
}
inline auto raw_texture::as_texture_2d_array_ms() const
{
    return texture_2d_array_ms::from_raw(shared_from_this());
}
inline auto raw_texture::try_as_texture_2d_array_ms() const
{
    return texture_2d_array_ms::try_from_raw(shared_from_this());
}
inline auto raw_texture::as_texture_cube_ms() const
{
    return texture_cube_ms::from_raw(shared_from_this());
}
inline auto raw_texture::try_as_texture_cube_ms() const
{
    return texture_cube_ms::try_from_raw(shared_from_this());
}
inline auto raw_texture::as_texture_cube_array_ms() const
{
    return texture_cube_array_ms::from_raw(shared_from_this());
}
inline auto raw_texture::try_as_texture_cube_array_ms() const
{
    return texture_cube_array_ms::try_from_raw(shared_from_this());
}
} // namespace sg
