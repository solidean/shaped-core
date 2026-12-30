#include "viewer_test_env.hh"

#include <clean-core/container/array.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/record/log.hh> // CC_LOG_ERROR
#include <clean-core/string/format.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <nexus/async-test.hh>
#include <nexus/test.hh>
#include <nexus/tests/known_issues.hh>
#include <nexus/tests/thorough.hh> // nx::is_thorough
#include <shaped-graphics/all.hh>
#include <shaped-viewer/all.hh>
#include <typed-geometry/scalar/scalar.hh> // tg::abs

#if SV_TEST_HAS_DX12
#include <shaped-graphics/backends/dx12/dx12_context.hh> // sg::create_dx12_context, the reference beside vulkan
#endif
#if SV_TEST_HAS_VULKAN
#include <shaped-graphics/backends/vulkan/vulkan_context.hh> // sg::create_vulkan_context
#endif

using namespace cc::primitive_defines;

// The path tracer over every way the generator spells a material, traced on dx12 and on vulkan from the one SGL source.
//
// Each item shades with its own material permutation: constants, mesh attributes, a texture, a cutout, each builtin type, and quadrics.
// On every dx12 adapter each case must trace a lit, finite image.
// On vulkan each case must also agree with dx12 hardware to rounding, which is what holds the one source to one picture.
//
// Every scene is open, so rays escape to the environment, and lit by one rect light both strategies of the MIS reach.
// The panel stands under a rotated, non-uniformly scaled placement, so the normal goes through the inverse transpose.

namespace
{
/// What one case varies: the materials and the geometry beside the floor.
enum class trace_case
{
    pbr,               ///< the builtin `pbr` type, per-triangle attributes on every mesh
    openpbr_constants, ///< `openpbr` with constants a material binds, coat and anisotropy included
    mesh_attributes,   ///< `openpbr` reading per-vertex colors, normals and a tangent frame
    textured,          ///< a base color texture through uvs past [0, 1], sampled nearest and clamped / mirrored
    cutout,            ///< a stochastic per-vertex opacity, an alpha-cutoff one, and the quadrics beside them
    unlit,             ///< the builtin `unlit` type
    quadrics,          ///< spheres, a capped cylinder and a cone, per-primitive colors read through the batch
};

[[nodiscard]] cc::string_view name_of(trace_case c)
{
    switch (c)
    {
    case trace_case::pbr:
        return "pbr";
    case trace_case::openpbr_constants:
        return "openpbr constants";
    case trace_case::mesh_attributes:
        return "mesh attributes";
    case trace_case::textured:
        return "textured";
    case trace_case::cutout:
        return "cutout";
    case trace_case::unlit:
        return "unlit";
    case trace_case::quadrics:
        return "quadrics";
    }
    return "";
}

/// What one case traces.
struct case_scene
{
    cc::vector<sv::scene_item> items;
    cc::vector<sg::tlas_instance> instances;

    /// The permutations the instances' offsets index, two records each, as `view_renderer` lays them out.
    cc::vector<sv::material_permutation const*> hit_groups;
    bool has_quadrics = false;

    sv::camera camera;
    sv::pt_light_table lights;
    sv::background environment;
};

constexpr i32 image_size = 48;
constexpr i32 samples_per_pixel = 8;
constexpr i32 max_bounces = 4;

/// The placements, row-major 3x4: the identity, and the panel's 30-degree turn about y, twice as tall as wide.
constexpr float identity_placement[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
constexpr float panel_placement[12] = {0.8660254f, 0, 0.5f, 0.3f, 0, 2.0f, 0, 0, -0.5f, 0, 0.8660254f, 0.5f};

[[nodiscard]] sv::material_type_id type_of(cc::string_view name)
{
    return sv_test::shared_material_library().acquire_type(name).value();
}

/// A material of builtin type `type`, binding `overrides`.
[[nodiscard]] sv::material_id material_of(cc::string name,
                                          cc::string_view type,
                                          cc::vector<sv::material_attribute_binding> overrides)
{
    return sv_test::shared_material_library().acquire(
        sv::material::create(cc::move(name), type_of(type), cc::move(overrides)));
}

/// The panel's quad, as six unshared vertices: two triangles over the unit square of its own plane.
[[nodiscard]] cc::vector<tg::pos3f> panel_positions()
{
    auto out = cc::vector<tg::pos3f>();
    auto const a = tg::pos3f(0, 0, 0);
    auto const b = tg::pos3f(1, 0, 0);
    auto const c = tg::pos3f(1, 1, 0);
    auto const d = tg::pos3f(0, 1, 0);
    for (auto const& p : {a, b, c, a, c, d})
        out.push_back(p);
    return out;
}

/// A per-vertex attribute of the panel: a value for each of its four corners, spread over the six vertices the way the corners repeat.
template <class T>
[[nodiscard]] sv::mesh_attribute panel_attribute(cc::string name, T const& a, T const& b, T const& c, T const& d)
{
    auto values = cc::vector<T>();
    for (auto const& v : {a, b, c, a, c, d})
        values.push_back(v);
    return sv::mesh_attribute::create(cc::move(name), sv::attribute_frequency::per_vertex, cc::move(values));
}

/// A rotation about the tangent-space normal by `degrees`, as the xyzw quaternion a tangent frame attribute holds.
[[nodiscard]] tg::vec4f rotation_about_z(float degrees)
{
    auto const half = degrees * 0.5f * 3.14159265f / 180.0f;
    return tg::vec4f(0, 0, tg::sin(tg::angle_f::make_from_radians(half)), tg::cos(tg::angle_f::make_from_radians(half)));
}

/// A 4x4 rgba8 checker of eight colors, so a nearest sample tells every texel apart and an address mode shows at the edges.
[[nodiscard]] sv::texture_data checker_texture()
{
    auto pixels = cc::array<byte>::create_defaulted(4 * 4 * 4);
    for (auto y = 0; y < 4; ++y)
        for (auto x = 0; x < 4; ++x)
        {
            auto const i = (y * 4 + x) * 4;
            pixels[i + 0] = byte(40 + 60 * x);
            pixels[i + 1] = byte(220 - 50 * y);
            pixels[i + 2] = byte((x + y) % 2 == 0 ? 200 : 30);
            pixels[i + 3] = byte(255);
        }
    return sv::texture_data::create(cc::move(pixels), sg::pixel_format::rgba8_unorm, 4, 4);
}

/// The panel this case shades, as a mesh: positions, attributes and textures, under `material`.
[[nodiscard]] sv::mesh panel_mesh(trace_case c)
{
    auto mesh = sv::mesh{.name = cc::format("cross-backend panel ({})", name_of(c)),
                         .geometry = sv::triangle_geometry::create_from_positions(panel_positions())};

    switch (c)
    {
    case trace_case::pbr:
    {
        auto const red
            = sv_test::pbr_material{.base_color = tg::vec3f(0.7f, 0.2f, 0.1f), .metallic = 0.2f, .roughness = 0.4f};
        auto const materials = cc::array<sv_test::pbr_material>{red, red};
        mesh.attributes = sv_test::pbr_face_attributes(materials);
        mesh.material = sv::default_material(sv_test::shared_material_library());
        break;
    }
    case trace_case::openpbr_constants:
    {
        auto overrides = cc::vector<sv::material_attribute_binding>();
        overrides.push_back(sv::material_attribute_binding::of("base_color", tg::vec3f(0.2f, 0.5f, 0.8f)));
        overrides.push_back(sv::material_attribute_binding::of("base_metalness", 0.3f));
        overrides.push_back(sv::material_attribute_binding::of("specular_roughness", 0.25f));
        overrides.push_back(sv::material_attribute_binding::of("specular_roughness_anisotropy", 0.6f));
        overrides.push_back(sv::material_attribute_binding::of("coat_weight", 0.5f));
        overrides.push_back(sv::material_attribute_binding::of("coat_roughness", 0.1f));
        overrides.push_back(sv::material_attribute_binding::of("fuzz_weight", 0.3f));
        overrides.push_back(sv::material_attribute_binding::of("thin_film_weight", 0.4f));
        mesh.material
            = material_of("cross-backend openpbr constants", sv::builtin_material::openpbr, cc::move(overrides));
        break;
    }
    case trace_case::mesh_attributes:
    {
        mesh.attributes.push_back(panel_attribute<tg::vec3f>("base_color", tg::vec3f(0.9f, 0.1f, 0.1f),
                                                             tg::vec3f(0.1f, 0.9f, 0.1f), tg::vec3f(0.1f, 0.1f, 0.9f),
                                                             tg::vec3f(0.9f, 0.9f, 0.1f)));
        mesh.attributes.push_back(panel_attribute<tg::vec3f>("normal", tg::vec3f(0.3f, 0.0f, 1.0f),
                                                             tg::vec3f(-0.2f, 0.2f, 1.0f), tg::vec3f(0.0f, -0.3f, 1.0f),
                                                             tg::vec3f(0.1f, 0.1f, 1.0f)));
        mesh.attributes.push_back(panel_attribute<tg::vec4f>("tangent_frame", rotation_about_z(0.0f),
                                                             rotation_about_z(20.0f), rotation_about_z(45.0f),
                                                             rotation_about_z(-30.0f)));
        mesh.attributes.push_back(panel_attribute<f32>("specular_roughness", 0.2f, 0.4f, 0.6f, 0.3f));
        auto overrides = cc::vector<sv::material_attribute_binding>();
        overrides.push_back(sv::material_attribute_binding::of("specular_roughness_anisotropy", 0.5f));
        mesh.material
            = material_of("cross-backend openpbr attributes", sv::builtin_material::openpbr, cc::move(overrides));
        break;
    }
    case trace_case::textured:
    {
        // Past [0, 1] on both axes, so the clamp and the mirror each decide some of the panel.
        mesh.attributes.push_back(panel_attribute<tg::vec2f>("uv", tg::vec2f(-0.5f, -0.5f), tg::vec2f(1.5f, -0.5f),
                                                             tg::vec2f(1.5f, 1.5f), tg::vec2f(-0.5f, 1.5f)));
        mesh.textures.push_back({.name = "base_color",
                                 .source = {.texture = checker_texture(),
                                            .sampler = {.min_filter = sg::sampler_filter::nearest,
                                                        .mag_filter = sg::sampler_filter::nearest,
                                                        .address_u = sg::sampler_address_mode::clamp_edge,
                                                        .address_v = sg::sampler_address_mode::mirror_repeat}}});
        mesh.material = material_of("cross-backend openpbr textured", sv::builtin_material::openpbr, {});
        break;
    }
    case trace_case::cutout:
    {
        // A coverage below 1 at three corners, so the stochastic test keeps a fraction of the panel and rejects the rest.
        mesh.attributes.push_back(panel_attribute<f32>("opacity", 0.2f, 0.9f, 0.5f, 1.0f));
        mesh.material = material_of("cross-backend openpbr cutout", sv::builtin_material::openpbr, {});
        break;
    }
    case trace_case::unlit:
    {
        auto overrides = cc::vector<sv::material_attribute_binding>();
        overrides.push_back(sv::material_attribute_binding::of("color", tg::vec3f(0.9f, 0.6f, 0.2f)));
        mesh.material = material_of("cross-backend unlit", sv::builtin_material::unlit, cc::move(overrides));
        break;
    }
    case trace_case::quadrics:
        mesh.material = material_of("cross-backend quadric panel", sv::builtin_material::openpbr, {});
        break;
    }
    return mesh;
}

/// The meshes and batches of `c`, acquired and uploaded, with their placements and hit groups; empty when one did not build.
[[nodiscard]] cc::optional<case_scene> make_scene(sv::gpu_resource_manager& resources, trace_case c)
{
    auto const gray = sv_test::pbr_material{.base_color = tg::vec3f(0.5f, 0.5f, 0.5f), .roughness = 1.0f};

    auto floor = sv_test::cornell_box{};
    sv_test::cb_push_quad(floor, tg::pos3f(-3, 0, -3), tg::pos3f(-3, 0, 3), tg::pos3f(3, 0, 3), tg::pos3f(3, 0, -3),
                          gray);

    auto box = sv_test::cornell_box{};
    sv_test::cb_push_box(box, tg::pos3f(-0.9f, 0.0f, -0.2f), tg::pos3f(-0.1f, 0.8f, 0.6f), gray);

    auto scene = case_scene{};
    auto placements = cc::vector<float const*>();
    scene.items.push_back(
        resources.acquire_scene_item(sv_test::as_mesh("cross-backend floor", floor.positions, floor.materials)));
    placements.push_back(identity_placement);

    // The box is the second material of the cutout case, an alpha cutoff stepping a constant opacity it leaves whole.
    auto box_mesh = sv_test::as_mesh("cross-backend box", box.positions, box.materials);
    if (c == trace_case::cutout)
    {
        auto overrides = cc::vector<sv::material_attribute_binding>();
        overrides.push_back(sv::material_attribute_binding::of("alpha_cutoff", 0.5f));
        box_mesh.attributes = {};
        box_mesh.attributes.push_back(
            sv::mesh_attribute::create("opacity", sv::attribute_frequency::per_triangle,
                                       cc::vector<f32>::create_filled(box.positions.size() / 3, 0.7f)));
        box_mesh.material
            = material_of("cross-backend openpbr alpha cutoff", sv::builtin_material::openpbr, cc::move(overrides));
    }
    scene.items.push_back(resources.acquire_scene_item(box_mesh));
    placements.push_back(identity_placement);

    scene.items.push_back(resources.acquire_scene_item(panel_mesh(c)));
    placements.push_back(panel_placement);

    // The cutout case holds the quadrics too, so one scene carries every shape of hit group the generator emits.
    if (c == trace_case::quadrics || c == trace_case::cutout)
    {
        auto set = sv::quadric_set();
        set.add_sphere(tg::sphere3f(tg::pos3f(1.3f, 0.45f, 0.2f), 0.45f));
        set.add_sphere(tg::sphere3f(tg::pos3f(0.6f, 0.2f, -0.8f), 0.2f));
        set.add_line(tg::segment3f(tg::pos3f(-1.6f, 0.0f, -0.6f), tg::pos3f(-1.4f, 1.1f, -0.4f)),
                     {.radius = 0.25f, .ends = sv::line_ends::flat});
        set.add_cone(tg::segment3f(tg::pos3f(1.6f, 0.0f, 1.2f), tg::pos3f(1.5f, 1.3f, 1.0f)), 0.4f, true);

        // One color per primitive, which a quadric batch numbers as `per_triangle`.
        auto colors = cc::vector<tg::vec3f>();
        for (auto i = 0; i < set.primitive_count(); ++i)
            colors.push_back(tg::vec3f(0.2f + 0.15f * float(i % 5), 0.8f - 0.1f * float(i % 7), 0.4f));
        set.attributes.push_back(
            sv::mesh_attribute::create("base_color", sv::attribute_frequency::per_triangle, cc::move(colors)));
        set.material = sv::default_material(sv_test::shared_material_library());

        scene.items.push_back(resources.acquire_scene_item(set));
        placements.push_back(identity_placement);
    }
    resources.wait_for_pending_uploads();

    // Laid out as `view_renderer` lays a view out: one hit group per distinct permutation, in first-use order, two records each.
    for (auto i = isize(0); i < scene.items.size(); ++i)
    {
        auto const& item = scene.items[i];
        auto const* const permutation = resources.shaders.find(item.shader_key);
        if (permutation == nullptr)
            return {};

        auto group = scene.hit_groups.size();
        for (auto g = isize(0); g < scene.hit_groups.size(); ++g)
            if (scene.hit_groups[g] == permutation)
                group = g;
        if (group == scene.hit_groups.size())
            scene.hit_groups.push_back(permutation);

        auto blas = sg::blas_handle();
        auto opaque = true;
        if (item.kind == sv::scene_item_kind::quadric_set)
        {
            auto const* const set = resources.quadrics.get_ptr(item.quadrics);
            if (set == nullptr)
                return {};
            blas = sv_test::blas_of(resources, item.quadrics);
            scene.has_quadrics = true;
        }
        else
        {
            auto const* const mesh = resources.meshes.get_ptr(item.mesh);
            if (mesh == nullptr)
                return {};
            blas = sv_test::blas_of(resources, item.mesh);
            opaque = !permutation->opacity.can_cut_out();
        }

        auto instance = sg::tlas_instance{.blas = blas,
                                          .instance_id = u32(i),
                                          .hit_group_offset = u32(group) * 2,
                                          .opaque_override = opaque};
        for (auto k = 0; k < 12; ++k)
            instance.transform[k] = placements[i][k];
        scene.instances.push_back(cc::move(instance));
    }

    scene.camera = sv::camera{.position = tg::pos3d(0.4, 1.6, -4.0)};
    scene.camera.projection.vertical_fov = tg::angle_d::make_from_degree(45.0);
    scene.lights = sv_test::light_table_of(
        {.center = tg::vec3f(0.2f, 2.5f, 0.3f), .half_x = 0.6f, .half_z = 0.4f, .emission = tg::vec3f(6.0f, 5.5f, 5.0f)});
    scene.environment = sv::background::gradient(tg::vec3f(0.3f, 0.4f, 0.6f), tg::vec3f(0.05f, 0.04f, 0.03f));
    return scene;
}

/// Says why a trace kept declining, since a hit group that never compiles is otherwise a silent timeout.
void report_unbuilt(cc::span<sv::material_permutation const* const> permutations)
{
    for (auto const* const p : permutations)
    {
        if (p == nullptr)
            continue;
        if (auto const* const e = p->hit_group->try_error(); e != nullptr)
            CC_LOG_ERROR("a hit group did not compile: {}\n--- source ---\n{}", e->underlying().to_string(), p->source);
    }
}

/// Traces `scene` once and hands back the image, empty where it never traced before the deadline.
/// Parameters by value, as a coroutine's must be.
cc::shared_async<cc::vector<tg::vec4f>> trace_once(sg::context* ctx, sv::gpu_resource_manager* resources, case_scene scene)
{
    auto fc = sv::default_frame_constants();
    fc.camera = sv::camera_record_of(scene.camera);
    fc.previous_camera = fc.camera;
    scene.lights.describe_in(fc);
    fc.samples_per_pixel = samples_per_pixel;
    fc.max_bounces = max_bounces;
    fc.rng_seed = 7u;

    auto const* const fallback = &resources->shaders.acquire_fallback();
    auto const* const quadric_fallback = scene.has_quadrics ? &resources->shaders.acquire_quadric_fallback() : nullptr;

    // A stand-in would trace another material, so the trace waits for every permutation of its own to land.
    auto const all_landed = [&]
    {
        for (auto const* const p : scene.hit_groups)
        {
            (void)ctx->backlog.start(p->hit_group);
            if (p->hit_group->try_value() == nullptr)
                return false;
        }
        return true;
    };

    auto image = cc::vector<tg::vec4f>();
    auto const loop_start = cc::current_time_steady_secs();
    while (image.empty())
    {
        (void)ctx->routines.tick();

        auto cmd = ctx->create_command_list();
        auto records = cc::vector<sv::shaders::tracer::instance_record>();
        for (auto i = isize(0); i < scene.items.size(); ++i)
        {
            auto const& item = scene.items[i];
            records.push_back(item.kind == sv::scene_item_kind::quadric_set
                                  ? resources->describe_instance(*cmd, item.quadrics, item.instance)
                                  : resources->describe_instance(*cmd, item.mesh, item.instance));
            auto const& instance = scene.instances[i];
            sv::place_instance_record(records.back(), instance, scene.hit_groups[instance.hit_group_offset / 2]->opacity);
        }

        auto const frame = ctx->transient.create_buffer_from_pod(*cmd, fc, sg::buffer_usage::readonly_buffer);
        auto const background = ctx->transient.create_buffer_from_pod(*cmd, sv::background_gpu::from(scene.environment),
                                                                      sg::buffer_usage::readonly_buffer);
        auto const instance_table
            = ctx->transient.create_buffer_from_data(*cmd, records, sg::buffer_usage::readonly_buffer);
        auto const light_buffer = sv_test::upload_lights(*cmd, scene.lights);
        auto const target = ctx->transient.create_texture_2d(
            {.format = sg::pixel_format::rgba32_float,
             .width = image_size,
             .height = image_size,
             .usage = sg::texture_usage::texture | sg::texture_usage::image | sg::texture_usage::copy_src});

        auto const bindless = resources->freeze();
        auto const outcome = all_landed() ? sv::pathtrace_routine::execute(*cmd, {.frame = frame,
                                                                                  .background = background,
                                                                                  .instances = scene.instances,
                                                                                  .output = target,
                                                                                  .instance_table = instance_table,
                                                                                  .lights = light_buffer,
                                                                                  .hit_groups = scene.hit_groups,
                                                                                  .fallback = fallback,
                                                                                  .quadric_fallback = quadric_fallback,
                                                                                  .bindless = &bindless})
                                          : sg::routine_outcome::declined;
        auto const traced = outcome == sg::routine_outcome::executed;

        auto back = cc::optional<sg::data_future<tg::vec4f>>();
        if (traced)
            back = sg::data_future<tg::vec4f>(cmd->download.bytes_from_texture(target.raw()));
        ctx->submit_command_list(cc::move(cmd));
        ctx->advance_epoch();
        (void)co_await ctx->idle_completion();

        if (!traced)
        {
            // Not a failure yet: a hit group or a state object has not landed, and the deadline turns a hang into a message.
            if (cc::current_time_steady_secs() - loop_start > 75.0)
            {
                report_unbuilt(scene.hit_groups);
                auto const stand_ins = cc::array<sv::material_permutation const*>{fallback, quadric_fallback};
                report_unbuilt(stand_ins);
                co_return image;
            }
            sv_test::drive_ambient_work();
            continue;
        }

        (void)co_await ctx->idle_completion(); // an epoch advance drains the GPU but not the readback actor
        auto const pixels = back.value().try_get_data();
        if (!pixels.has_value())
            co_return image;
        for (auto const& px : pixels.value().span())
            image.push_back(px);
    }
    co_return image;
}

/// Case `c` traced on `ctx`, through `resources`, which must be `ctx`'s.
cc::shared_async<cc::vector<tg::vec4f>> image_of(sg::context* ctx, sv::gpu_resource_manager* resources, trace_case c)
{
    auto const scene = make_scene(*resources, c);
    REQUIRE(scene.has_value());
    auto image = co_await trace_once(ctx, resources, scene.value());
    co_await cc::async_settled(sv::background_work(*ctx));
    co_return image;
}

/// The mean of every color channel, after checking the image traced at all and holds no NaN or infinity.
[[nodiscard]] float checked_mean(cc::vector<tg::vec4f> const& image, cc::string_view where)
{
    REQUIRE(image.size() == image_size * image_size);
    auto sum = 0.0;
    auto non_finite = isize(0);
    for (auto const& px : image)
        for (auto c = 0; c < 3; ++c)
        {
            auto const v = px[c];
            if (!(v == v) || tg::abs(v) > 1e30f)
                ++non_finite;
            else
                sum += v;
        }
    CHECK(non_finite == 0).context(cc::format("{}: {} channels are not finite", where, non_finite));
    return float(sum / double(image.size() * 3));
}

/// How far one SGL source traced on two APIs may stray apart, relative to a channel's value.
/// The drivers compile DXIL and SPIR-V each their own way, and DXC compiles without `-Gis`, so terms reassociate apart.
/// Measured at most 3.5e-6 on an RTX 5070 Laptop and 7.5e-6 on an RTX 3080 Ti Laptop; a value that diverged differs by
/// orders of magnitude more, so the bound has room for another GPU's rounding and still catches that.
constexpr float k_across_api_tolerance = 1e-4f;
/// Two routes on one API differ only where an optimizer reassociated, so they are held to what two APIs are.
constexpr float k_native_route_tolerance = k_across_api_tolerance;

/// The smallest value a difference is measured relative to.
constexpr float k_relative_floor = 1e-3f;

/// The largest difference of any channel between two images of one scene, relative to its value, and how many pixels differ.
/// A channel's value is floored at `k_relative_floor`, near these scenes' own scale, so a near-black pixel cannot set the bound.
struct image_difference
{
    float max_abs = 0.0f;
    float max_relative = 0.0f;
    isize differing_pixels = 0;
};

[[nodiscard]] image_difference difference_of(cc::vector<tg::vec4f> const& a, cc::vector<tg::vec4f> const& b)
{
    auto d = image_difference{};
    for (auto i = isize(0); i < a.size(); ++i)
    {
        auto differs = false;
        for (auto c = 0; c < 3; ++c)
        {
            auto const delta = tg::abs(a[i][c] - b[i][c]);
            d.max_abs = delta > d.max_abs ? delta : d.max_abs;
            auto const magnitude = tg::abs(a[i][c]);
            auto const relative = delta / (magnitude > k_relative_floor ? magnitude : k_relative_floor);
            d.max_relative = relative > d.max_relative ? relative : d.max_relative;
            differs = differs || a[i][c] != b[i][c];
        }
        d.differing_pixels += differs ? 1 : 0;
    }
    return d;
}

/// Whether this device and this build can trace at all; the reason to skip when not.
[[nodiscard]] cc::optional<cc::string_view> cannot_trace(sg::context& ctx)
{
    auto probe = ctx.create_command_list();
    auto const supported = probe->raytracing.is_supported() && ctx.supports(sg::feature::raytracing_pipeline);
    ctx.drop_command_list(cc::move(probe));
    if (!supported)
        return cc::string_view("device reports no ray-tracing pipelines");
    if (!sv_test::shared_env().has_compiler)
        return cc::string_view("no SGL compiler for this backend to build the path-tracing shaders");
    return {};
}

constexpr trace_case all_cases[] = {trace_case::pbr,
                                    trace_case::openpbr_constants,
                                    trace_case::mesh_attributes,
                                    trace_case::textured,
                                    trace_case::cutout,
                                    trace_case::unlit,
                                    trace_case::quadrics};

/// The one case holding every shape of hit group the generator emits: an opaque triangle (the floor), a cutout triangle
/// with its any-hits, and a procedural one; every spelling only under --thorough.
/// A debug build compiles each spelling's hit groups through an unoptimized SGL front end, which is what this narrows.
constexpr trace_case default_cases[] = {trace_case::cutout};

[[nodiscard]] cc::span<trace_case const> cases_to_trace()
{
    if (nx::is_thorough())
        return all_cases;
    return default_cases;
}
} // namespace

// an entry driver per backend invokes it, which a build with vulkan alone has none of
#if SV_TEST_HAS_DX12 || SV_TEST_HAS_METAL
ASYNC_INVOCABLE_TEST("sv::pathtrace_routine - every material spelling traces a lit, finite image",
                     (sg::context_handle const& ctx_h))
{
    if (auto const reason = cannot_trace(*ctx_h); reason.has_value())
        SKIP(reason.value());
    // In sequence on the one context rather than as sections, which would bring the invocation up again per case.
    auto resources = sv::gpu_resource_manager::create(*ctx_h);
    for (auto const c : cases_to_trace())
    {
        auto const image = co_await image_of(ctx_h.get(), &resources, c);
        auto const mean = checked_mean(image, name_of(c));
        CHECK(mean > 0.05f).context(cc::format("{}: the scene is lit, or nothing traced; mean {}", name_of(c), mean));
    }
}
#endif

#if SV_TEST_HAS_VULKAN
// The same scenes on vulkan, whose context this test brings up itself: sv's other GPU tests are dx12's alone.
//
// One SGL source serves both APIs, so the vulkan image is held to the dx12 hardware one to rounding.
// Without a dx12 hardware device the vulkan images are held to being lit and finite alone.
// Never beside the hardware driver: a second direct queue on its device faults AMD's; issue: bug-sv-gpu-hang-first-run-restoring-raster-blobs
ASYNC_TEST("sv vulkan - the path tracer traces what it traces on dx12, to rounding",
           nx::config::exclusive("capture-environment"),
           nx::config::thorough_only)
{
    // what one SGL source traces on two APIs is the shader compiler's, which no preset's flags change
    if (nx::is_smoke())
        SKIP("a smoke run: the default preset holds vulkan's image to dx12's");
    auto ctx = sg::create_vulkan_context({.enable_validation_layers = true});
    if (ctx.has_error())
        SKIP("no vulkan device");
    if (auto const reason = cannot_trace(*ctx.value()); reason.has_value())
        SKIP(reason.value());
    if (auto const* issue = sg::known_issue_affecting(*ctx.value(), "amd-vulkan-cutout-trace-after-another-hangs"))
        nx::skip_known_issue(issue->id, issue->symptom);

    auto reference = cc::optional<sg::context_handle>();
#if SV_TEST_HAS_DX12
    // The debug layer has to be active before the process's first dx12 device, and this test may race dx12-entry.cc's
    // drivers to it, so the reference asks for the layer exactly as they do.
    auto made = sg::create_dx12_context(
        {.activate_global_debug_layer = true, .adapter = sg::backend::dx12::dx12_adapter::hardware});
    if (made.has_value() && !cannot_trace(*made.value()).has_value())
        reference.emplace_value(made.value());
#endif
    auto const has_reference = reference.has_value();
    auto resources = sv::gpu_resource_manager::create(*ctx.value());
    auto reference_resources = cc::optional<sv::gpu_resource_manager>();
    if (has_reference)
        reference_resources.emplace_value(sv::gpu_resource_manager::create(*reference.value()));
    for (auto const c : cases_to_trace())
    {
        auto const own = co_await image_of(ctx.value().get(), &resources, c);
        auto const mean = checked_mean(own, cc::format("{} on vulkan", name_of(c)));
        CHECK(mean > 0.05f).context(cc::format("{} on vulkan: the scene is lit; mean {}", name_of(c), mean));
        if (!has_reference)
        {
            CC_LOG_INFO("cross-backend trace, {} on vulkan: no dx12 hardware device to hold it to", name_of(c));
            continue;
        }

        auto const held = co_await image_of(reference.value().get(), &reference_resources.value(), c);
        REQUIRE(held.size() == own.size());
        auto const d = difference_of(held, own);
        CC_LOG_INFO("cross-backend trace, {}: max abs diff {}, max relative diff {}, {} of {} pixels differ",
                    name_of(c), d.max_abs, d.max_relative, d.differing_pixels, own.size());
        CHECK(d.max_relative <= k_across_api_tolerance)
            .context(cc::format("{}: {} of {} pixels differ, by up to {} ({} relative)", name_of(c), d.differing_pixels,
                                own.size(), d.max_abs, d.max_relative));
    }
    CHECK(!ctx.value()->is_device_lost());
}

namespace
{
/// Traces every case on `native`, whose shaders are SGL's own binary, and holds each image to `reference`'s through DXC.
cc::shared_async<cc::unit> held_to_dxc(sg::context_handle native, sg::context_handle reference, cc::string_view api)
{
    auto resources = sv::gpu_resource_manager::create(*native);
    auto reference_resources = sv::gpu_resource_manager::create(*reference);
    for (auto const c : cases_to_trace())
    {
        auto const own = co_await image_of(native.get(), &resources, c);
        auto const mean = checked_mean(own, cc::format("{} through SGL's {}", name_of(c), api));
        CHECK(mean > 0.05f).context(cc::format("{} on {}: the scene is lit; mean {}", name_of(c), api, mean));
        auto const held = co_await image_of(reference.get(), &reference_resources, c);
        REQUIRE(held.size() == own.size());
        auto const d = difference_of(held, own);
        CC_LOG_INFO("native route trace, {} on {}: max abs diff {}, max relative diff {}, {} of {} pixels differ",
                    name_of(c), api, d.max_abs, d.max_relative, d.differing_pixels, own.size());
        CHECK(d.max_relative <= k_native_route_tolerance)
            .context(cc::format("{} on {}: {} of {} pixels differ, by up to {} ({} relative)", name_of(c), api,
                                d.differing_pixels, own.size(), d.max_abs, d.max_relative));
    }
    CHECK(!native->is_device_lost());
    co_return;
}
} // namespace

// The path tracer and every material's hit group through SGL's own DXIL and SPIR-V, each held to DXC's image on its API.
// Never beside the hardware driver: a second direct queue on its device faults AMD's; issue: bug-sv-gpu-hang-first-run-restoring-raster-blobs
ASYNC_TEST("sv - the path tracer through SGL's binary traces what DXC's traces, on dx12 and on vulkan",
           nx::config::exclusive("capture-environment"),
           nx::config::thorough_only)
{
    if (nx::is_smoke())
        SKIP("a smoke run: the default preset holds the routes to each other");
#if SV_TEST_HAS_DX12
    auto dx12_reference = sg::create_dx12_context(
        {.activate_global_debug_layer = true, .native_dxil = false, .adapter = sg::backend::dx12::dx12_adapter::hardware});
    auto dx12_native = sg::create_dx12_context(
        {.activate_global_debug_layer = true, .native_dxil = true, .adapter = sg::backend::dx12::dx12_adapter::hardware});
    if (dx12_reference.has_value() && dx12_native.has_value() && !cannot_trace(*dx12_native.value()).has_value())
        co_await held_to_dxc(dx12_native.value(), dx12_reference.value(), "DXIL");
#endif

    auto vulkan_reference = sg::create_vulkan_context({.enable_validation_layers = true, .native_spirv = false});
    auto vulkan_native = sg::create_vulkan_context({.enable_validation_layers = true, .native_spirv = true});
    if (vulkan_reference.has_value() && vulkan_native.has_value() && !cannot_trace(*vulkan_native.value()).has_value())
    {
        co_await held_to_dxc(vulkan_native.value(), vulkan_reference.value(), "SPIR-V");
    }
}
#endif
