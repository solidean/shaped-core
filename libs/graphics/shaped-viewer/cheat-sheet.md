# shaped-viewer cheat sheet

Professional, RTX-enabled visualization renderer.
Namespace `sv`.
Depends on shaped-rendering.
Headers are included by full path from `src/`: `#include <shaped-viewer/<name>.hh>`.
The authoring surface sits at the root; everything else is one folder down — `scene/` (what goes into a view), `view/` (what a view is), `layout/`, `resources/`, `rendering/`.

> **Scope note:** early stage, in three layers.
> A frame is authored through the fluent handles (`sv::interactive` → `frame` → `window_ref` → `view_ref` → `scene_ref`), flattened into a `render_plan`, and replayed by `viewer_renderer`.
> A **view is the definition of one texture**, and a view's layer may itself be a whole layout tree — so views nest, at any depth.
> Tracing needs a backend with ray-tracing pipelines: every shader is SGL, and the path tracers run on dx12, vulkan and metal.
> A raster layer needs none, and `render_mode::automatic`, the default, rasterizes where the device cannot trace.
> The default context and the examples are dx12's on Windows and metal's on Apple platforms.
> The API is present everywhere; without a backend a routine just draws nothing.
> Format conventions live in [docs/guides/cheat-sheets.md](../../../docs/guides/cheat-sheets.md).

```cpp
#include <shaped-viewer/all.hh>   // umbrella
```

**Recording domain:** `sv`.
Every `CC_LOG_*` and `CC_RECORD_*` site in this library is attributed to it; see [logging](../../base/clean-core/docs/logging.md).

## Describing a Frame

What to render, how a view is laid out, and what persists per view.

### Per-frame description — what to render

```cpp
sv::viewer_definition            // { vector<view_data> views; layout_tree nodes; view_index root_view; f32 display_scale; u32 sample_target; def[i] -> view_data& } — a whole frame, as two flat pools
sv::view_data                    // { view_id id; vec2i resolution; bool resolution_follows_layout; camera; vector<layer> layers; refresh_policy refresh; vector<temporal_input>; }
                                 //   the definition of ONE TEXTURE. Deliberately no position: the leaf referencing it decides where it goes,
                                 //   which is what makes "relayout must not restart a converged image" a property of the type
sv::layer                        // { layer_kind kind; layer_blend blend; float opacity; layout_node_id root_node; vector<scene_item> items; vector<scene_light> lights; optional<light> fallback_light; background; render_settings; vector<drawing_placement> drawings; vector<annotation_record> annotations; vector<decal_placement> decals; }
sv::layer_kind                   // layout | scene_3d | canvas | ui — composited in order, each over the ones before it
                                 //   a `layout` layer renders a whole tree INTO this view's texture; that is the recursion in the model
                                 //   canvas holds 2D drawings (view_ref::add_canvas); ui is not wired yet
sv::layer_blend                  // replace | over (premultiplied) — scene_3d is forced to replace until the raygen writes alpha
sv::primary_scene_3d(v) / sv::ensure_scene_3d(v)  // -> layer const* / layer& — the view's first traced layer, appended on demand
sv::refresh_policy               // { float rate; } — fraction of the loop's rate: 1 every frame, 0.5 every second, 0 only on invalidation
sv::temporal_input               // { u64 id; optional<vec2i> resolution; pixel_format; u64 reset_hash; } — unset resolution = the view's own
sv::temporal_inputs_of(view_data) -> vector<temporal_input>  // what the view declared, PLUS one rgba32_float accumulator per scene_3d layer
sv::temporal_id::accumulation(layer) -> u64   // the id a traced layer accumulates under; >= caller_range_end, so a caller cannot collide
sv::view_id                      // stable identity across frames; view_id::from_string("main", seed=0) — keys everything a view keeps
                                 //   the WHOLE string is hashed, `##` included, so "angle##0" and "angle##1" are two views
sv::view_index                   // enum class : u32 — a view's slot in `viewer_definition::views` THIS frame; not an identity, so never persist one
sv::display_name_of("angle##0")  // -> "angle"; the id up to its first ##, and what a view's display name defaults to
sv::push_id_seed(seed, "name") / (seed, i64 n)  // fold a scope into a seed; what frame::push_id does, for a caller minting ids by hand
sv::camera                       // { pos3d position; quat_d orientation; camera_projection projection; } — double-precision pose + projection
sv::camera::looking_at(eye, target, up=+y)     // -> camera at eye aimed at target (static factory); default projection
sv::camera::orbiting(target, distance, azimuth, elevation)  // -> camera orbiting target, looking inward (azimuth around +y, elevation off the horizon)
sv::camera::look_rotation(eye, target, up=+y)  // -> quat_d aiming from eye at target (static); cam.look_at(target, up=+y) sets it from position
cam.basis()                      // -> camera_basis { vec3d right, up, forward } — the world axes a screen-space drag is expressed in
sv::camera_projection            // { kind; angle_d vertical_fov; f64 view_height; f64 aspect_ratio; f64 near_plane; f64 far_plane; }
                                 //   kind = projection_kind::perspective (a pinhole, vertical_fov) or ::orthographic (view_height meters high,
                                 //   raster depth linear up to far_plane); traced, raster and hybrid alike
sv::camera_record_of(cam)        // -> shaders::tracer::camera_record (the GPU basis: forward/right_scaled/up_scaled); aspect from projection.aspect_ratio
sv::render_settings              // { int samples_per_pixel, max_bounces; render_mode mode; int rounds_per_frame; f32 motion_hold_ms; sr::reconstruct_settings reconstruct; sr::display_transform display; } — per-layer integration controls (no light/sky: those are on the view)
                                 //   samples_per_pixel is the megakernel's alone; the wavefront's still frame runs rounds_per_frame (8), a moving one drains
                                 //   environment_estimate (exact): the sky's unshadowed light taken whole, samples only for what is blocked
sv::environment_estimate         // sampled | exact (default) — exact takes a face open to the sky's noise away; under a probe only, a dome is sampled
sv::viewer_config::frame_budget_ms // (16) the GPU ms a frame's still wavefront and hybrid layers share, split evenly; a wavefront fits its share with whole rounds, then a partial fill
                                 //   a still hybrid frame packs as many samples as its share holds, from measured GPU time per sample (up to 32)
                                 //   0 runs rounds_per_frame at full fill; a headless viewer forces 0; a plan built by hand takes viewer_definition::still_budget_ms (0)
settings.noise_target            // (0) the megakernel's per-pixel stop: the standard error a pixel's mean may keep, after a Reinhard curve on the display's scale
                                 //   0.004 is about one 8-bit step; each pixel keeps its own count and variance, takes 16 frames first, then stops at the target
                                 //   a layer whose every pixel is down to it is at its target (temporal_slot::noise_settled), so a capture moves on
                                 //   a capture under SC_CAPTURE_BUDGET is a final render: automatic -> megakernel, >= 8 bounces, noise_target 0.004,
                                 //   1 spp a frame where budget / frames < 0.15 s, so an image of one traced frame still fits its share,
                                 //   dlss_rr/metalfx_rr on the mean with its history kept where present, else spatial (per-pixel counts); never OIDN
def.still_samples_per_frame      // (1) the samples a still hybrid frame packs where no budget decides; a capture sets 16
                                 //   a packed sample is the one its own frame would draw (seed, jitter, weight), so only the speed changes, never the image
                                 //   one upload, TLAS and G-buffer per pack; never past sample_target or frame_target; not while a temporal member reads fresh samples
sv::wavefront_routine::drain_rounds(max_bounces) // -> i32: a moving frame's rounds, max_bounces + free_refractions (8) + 2 + medium_roulette_after (16, pt.roulette_after)
sv::render_mode              // automatic (default) | megakernel | wavefront | raster | raster_bound | hybrid — switching restarts the layer; the wavefront reads rounds_per_frame instead of samples_per_pixel
                                 //   automatic: the hybrid (deferred) where the device has raytracing_pipeline and ray_query, raster with one warning where not;
                                 //   raster_bound where the device lacks binding_arrays too, as WebGPU does (docs/plans/raster-bound.md)
                                 //   a layer left automatic that names no denoiser gets automatic's; name `wavefront` for full global illumination
                                 //   the viewer resolves it before planning, and a plan built by hand traces it with the wavefront
sv::resolve_render_mode(ctx, m)  // -> render_mode: m itself unless automatic
sv::is_rasterized(m)             // -> bool: raster or raster_bound, which trace no ray
                                 //   raster: the same materials drawn, lit directly and unshadowed, final every frame, never denoised (docs/raster.md)
                                 //   reconstruct defaults to denoiser none; NOTHING in it restarts accumulation (see "Denoising" below)
                                 //   sv owns reconstruct.fresh_samples and reconstruct.upscaler, and overwrites whatever a caller set: each half of the hand-off runs with its own value
                                 //   a NAMED upscaler (fsr) at scale native still follows a hybrid layer's temporal member, as anti-aliasing; everywhere else at native the upscaler is none
                                 //   display: exposure (stops) and curve, applied where the parent composites the layer; never restarts; the default curve none passes radiance through unencoded
                                 //   display.automatic: the viewer meters the layer's image and adapts toward middle gray, a fifth per reading; exposure is then the compensation
sv::scene_item                   // { scene_item_kind kind; mesh_id mesh; instance_id instance; hash128 permutation; tg::affine_transform3f transform; } — triangle_mesh only for now
                                 //   mint one with resources.acquire_scene_item(mesh); the three ids have to come from ONE material resolution
                                 //   build the placement with tg's factories (make_rotation(quat), make_translation(vec), make_from_linear_mat(mat3)) and tg::compose
                                 //   default-constructs to the identity; the renderer packs its linear part + translation into the TLAS's row-major 3x4
sv::light                        // ONE record for every kind of light, tagged by the path the tracer takes (docs/lights.md); factories are the only way to build one
sv::light::point(p) / ::spot(p, dir, outer, inner = 0) / ::rect(center, half_u, half_v) / ::rect(similarity, half_extents) / ::directional(dir) / ::sun(dir, diameter = 0.53 deg)
                                 //   each picks its path and natural unit: candela for point/spot, nits for rect, lux for directional/sun; sun(dir, 0) IS directional
                                 //   rect(center, u, v) emits along cross(u, v), and u, v must be perpendicular — the placement cannot shear
l.candela(v) / .lux(v) / .nits(v) / .lumens(v)   // -> light& — value and unit together; a unit the path cannot mean ASSERTS, and leaves l unchanged
l.color(c) / .exposure(stops) / .face(light_face) / .cone(inner, outer) / .spread(half_angle)   // face: area only; cone: never on a distant light; spread: area only
l.visible_to_camera(bool = true) / .casts_shadows(bool)   // seen by the camera: off by default, rect or sun only; shadows: on by default
l.path() -> light_path           // point | area | distant_point | distant_disc — the integrator's branches, not a list of shapes
l.placement                      // tg::similarity_transform3f; a light points along its -Z (a spot's axis, a rect's front, a sun's travel)
l.emission                       // light_emission { color, intensity, unit, exposure, face, visible_to_camera, casts_shadows } — a plain aggregate, so designated initializers work
sv::light_problem(l)             // -> string_view, empty when valid; what the setters, add_light and light_record_of assert on — so a direct field write is caught before the GPU
sv::light_unit                   // candela | lux | nit | lumen; ONE NIT IS ONE UNIT OF TRACER RADIANCE, the same as OpenPBR emission_luminance
sv::scene_light                  // { light_id id; light light; } — one light as a layer holds it
sv::light_record_of(light)       // -> shaders::tracer::light_record, 96 bytes, tagged by path; emission is point intensity / rect radiance / parallel irradiance / sun radiance; the cone is glTF's scale + offset
sv::background                   // { vec3f sh[16]; bool is_dome; dome analytic; } — order-3 RGB SH environment a missed ray sees, or an analytic dome every renderer evaluates and samples exactly
sv::background::of_dome(d)       // -> background — the dome, its SH projected in closed form; seen_from(camera) turns a following dome to the camera
sv::dome                         // { horizon, zenith, rise_start, backdrop_scale, lobes[4], lobe_count, follows_camera } — a gradient plus vMF lobes; a missed camera ray sees the gradient alone, times backdrop_scale
sv::camera_relative_direction(azimuth, elevation) // -> vec3f in a following dome's frame: azimuth toward the camera's left, 0 behind the camera
scene.studio({...})              // the studio spec on a layer: dome, no fallback light, neutral display at the derived exposure, the floor (scene/studio.hh)
sv::studio_dome(setup, H) / sv::studio_exposure(dome) / sv::studio_floor(height, half_extent) / sv::studio_camera(bounds, view, aspect, front_azimuth)
sv::background::uniform(radiance)              // -> background — the same radiance in every direction (band 0 alone)
sv::background::gradient(zenith, nadir)        // -> background — vertical (+y) gradient, exact: zenith straight up, nadir straight down, their average on the horizon
sv::background::lobe(direction, radiance)      // -> background — soft lobe peaking at exactly `radiance` along `direction` (normalized for you); a fill, NEVER a sun: no shadow, a smeared reflection
                                               //   truncated clamped cosine, so it leaves a floor (3/34 of the peak across, 1/17 behind) and dips slightly negative in the ring between
sv::background::studio()                       // -> background — neutral gray brighter overhead
sv::daylight()                                 // -> sky_and_sun { background sky; light sun; } — the sky holds NO sun; set both: background(d.sky) + add_light("sun", d.sun)
bg.combined_with(other) / bg.scaled(factor)    // -> background — SH is linear, so environments superpose and scale; how a gradient and a lobe compose
sv::background_gpu::from(bg)     // -> background_gpu { vec4f sh[16]; } — GPU lane layout (each coeff widened to a vec4); the miss reads it as `traced.background`
```

### Layout — the tree a view is filled with

```cpp
sv::layout_tree                  // { vector<layout_node> nodes; } — one flat pool per frame; every layout layer names a root in it
sv::layout_node_id               // enum class : u32 — a node's slot in a tree; t[id] indexes, sv::invalid_node is the "no node" sentinel
t.add_container(parent, style, grid) / t.add_leaf(parent, leaf, style) / t.add_relative(parent, placement, style)
                                 //   all -> layout_node_id; parent == sv::invalid_node makes a fresh root
sv::layout_kind                  // grid | relative | leaf              — one tiling kind; grid_params says linear, fixed or automatic
sv::layout_node                  // { layout_kind kind; box_style style; grid_params grid; relative_placement placement; vector<layout_node_id> children; layout_leaf leaf; }
sv::box_style                    // { box_insets margin; int border; vec4f border_color, background_color; box_insets padding; int spacing; }
                                 //   outside-in: margin, the border band, padding, then the content box children tile; spacing separates siblings
                                 //   a border with no alpha still reserves its width — that is how an invisible gutter is spelled
                                 //   background_color fills the whole border box, under the border and through the padding — padding has no color of its own
                                 //   it draws before the border and before every child, so it is also what colors the gutters between them
sv::box_insets                   // { int left, top, right, bottom; } — constructors rather than designated initializers
                                 //   `.padding = 8` (all four), `= {8, 4}` (horizontal, vertical), `= {1, 2, 3, 4}` (left, top, right, bottom)
                                 //   ::all(v) / ::symmetric(horizontal, vertical) are the named spellings of the first two
sv::relative_placement           // { pos2f position; vec2f size; vec2i position_offset, size_offset; } — fraction of the parent's content box, plus pixels
                                 //   a `relative` node is OUT OF FLOW: siblings tile as if it were absent, and it draws in front
sv::layout_leaf                  // { vector<view_index> views; vector<post_process> post_processes; fit_mode fit; sampler_mode sampler; bool allow_zoom; float zoom; pos2f zoom_center; bool title; vector<drawing_placement> title_text; }
sv::fit_mode                     // stretch | native                    (todo: fill, contain, crop)
sv::sampler_mode                 // nearest | linear                    (nearest + zoom is a pixel-exact readout)
sv::post_process                 // { post_process_kind kind; float split; bool horizontal; int separator_width; vec4f separator_color; } — none | wipe
sv::grid_params                  // { optional<int> cols, rows; float target_aspect, empty_penalty; }
                                 //   set both -> a fixed grid; set neither -> the auto-grid; set one -> the other follows the child count
                                 //   children fill row-major, so {.cols = 3} is rows of three, {.cols = 1} a column and {.rows = 1} a row

sv::resolve_layout(tree, root, rect) -> layout_solution   // { vector<resolved_item> items; } in DRAW order — a node's background, then its borders, then its children
sv::resolve_grid_dims(n, area_aspect, p) -> grid_dims     // the pinned / derived rule above; both counts >= 1
sv::auto_grid_dims(n, area_aspect, p) / subdivide_grid(rect, cols, rows, spacing) / subdivide_linear(rect, n, horizontal, spacing)
sv::inset(rect, insets) / border_box(rect, style) / content_box(rect, style) / border_bands(rect, width, out)
sv::has_visible_border(style) / has_visible_background(style)   // whether either is worth a draw; a border needs a width AND alpha, a background only alpha
```

The **default auto-grid** keeps cells near square: 1 fills, 2 side-by-side, 3 in a row, 4 as a 2x2, 5 as 3x2 (landscape).
The solvers are pure and unit-tested without a device ([tests/layout-test.cc](tests/layout-test.cc)).

### Persistent per-view state

Everything a view keeps across frames hangs off its `view_id`, in **one** store the frame owns — camera, controller, placement, zoom, composite target and accumulators together.

```cpp
sv::view_store                       // owned by sv::viewer, or by whoever drives view_renderer directly; NOT thread-safe
store.begin_frame(u64(ctx.current_epoch()))   // reclaim against the just-finished frame, then advance
store.get_or_create(id) / get / get_ptr       // get asserts the id exists; get_ptr is null when absent; both mark it used
store.peek(id) / peek_ptr(id)                 // the same pair without touching, so a hit-test cannot keep a view alive
store.set_payload_bytes(id, n)                // what the byte budget counts; view_renderer::resolve stamps it
store.accumulated_frames(id) -> u32           // one named slot's frame counter, defaulting to accumulation(0) — the layer, not the view
store.history_of(id) -> {seed_key, loading_frames}  // the key its random sequence is drawn from, equal on any machine for one image, and frames traced while loading
                                              //   read it once after a render: logging every frame changes the timing a flake hangs on
store.min_accumulated_samples(id) -> u32      // the fewest samples per pixel across every traced layer; sv::impl::min_accumulated_samples is the rule
store.is_accumulation_converged(id, samples = {}) -> bool  // every traced layer holds `samples`, or stopped at sv::accumulation_sample_cap
store.pixels_short_of_target(id) -> u32       // pixels of the traced layers still below their trace's target, as last read back
store.restart_accumulation(id)               // every traced layer starts over — for a change the trace hash cannot see
sv::impl::view_state                 // the record: display_name, controller, camera, placement, zoom, composite, temporal, last_refresh_frame
sv::impl::temporal_slot              // { texture_2d texture; u64 reset_hash; u32 accum_frame; u32 samples; ... }
sv::impl::restart_accumulation(slot) // frames, samples and the sample floors still in flight, all back to nothing
st.temporal                          // cc::map<u64, temporal_slot> — KEYED by temporal_input::id, not indexed by layer

sv::impl::keyed_cache<Key, Record>   // what it is built on — lru_pool's counterpart for NAMED state
c.begin_frame(tick, on_release)      // on_release frees the payload AND clears it; the cache never overwrites the record
sv::impl::keyed_cache_limits         // { i64 max_idle_frames_payload, max_idle_frames_entry; isize max_payload_bytes, max_entries; }
```

Two thresholds, because a view's textures are megabytes and go after ~60 idle frames, while the identity behind them costs a few dozen bytes and survives ~240.
That only works because the release hook clears the textures alone — a demotion that reset the record would take the camera with it.

`sg::render_routine::evict` no longer reaches an accumulated image, since none live on a routine.
What restarts a view after a shader reload is the reload generation `view_renderer` folds into its trace hash.

## Materials

Material types and instances, their data, and the shaders generated for them.

### Materials — a type, an instance, and the frequency chain

`material/material_library.hh` is the front door; it pulls in `material.hh` and `material_type.hh`.

```cpp
sv::material_type                // { string name; vector<material_signature_entry> signature; string shader; string opacity_attribute, opacity_cutoff_attribute, occlusion_attribute;
                                 //   string emission_color_attribute, emission_scale_attribute; hash128 hash; }
sv::material_type_description    // { name, signature, shader, opacity_attribute, opacity_cutoff_attribute, occlusion_attribute, emission_color_attribute, emission_scale_attribute; }
sv::material_type::create({.name = ..., .signature = ..., .shader = ..., ...})
                                 //   -> hashes all eight; asserts a name declared twice, a default that is not its format's size,
                                 //      an opacity, cutoff or occlusion attribute that is not a declared float, and a fragment that writes geometry_opacity
                                 //   occlusion_attribute: baked AO, which darkens the raster path's environment light alone; the tracer ignores it
                                 //   an emission color must be a declared float3 and a scale a float; a declaring type's fragment may not write surface.emission_*
t.declares_emission()            // -> bool; only such a type's instances light the scene (docs/lights.md#emissive-instances)
                                 //   shader: an SGL FRAGMENT, statements unindented, attributes immutable locals, `surface` the one `let mut`
t.find("roughness")              // -> material_signature_entry const*, null if the type does not read it
sv::material_signature_entry      // { string name; attribute_format format; vector<byte> default_value; bool is_final; }
sv::material_signature_entry::of("roughness", 0.5f)   // -> format deduced via attribute_format_of<T>; trailing bool pins it final
sv::material                     // { string name; material_type_id type; vector<material_attribute_binding> overrides; hash128 hash; }
sv::material::create(name, type, overrides)          // -> hashes type + overrides; validates NOTHING (it cannot see the type)
sv::material_signature_entry::of_rotation("tangent_frame", q)  // -> the same, blended as a QUATERNION across the hit triangle
                                 //   requires an f32x4; corners are hemisphere-aligned before the blend, which sv::interpolate_f4 would not do
sv::attribute_interpolation      // linear | rotation — a property of the DECLARATION, so it rides the type hash into the permutation key
sv::material_attribute_binding::of("roughness", 0.2f)          // -> a constant binding; trailing bool makes it final
sv::material_attribute_binding::of_texture(name, sample)       // -> a uv-sampled binding, from a texture_sample_source

sv::material_library::create()   // -> an empty library; register_builtin_material_types(lib) adds `openpbr`, `openpbr_relief`, `pbr` and `unlit`
                                 //   thread-safe: the process-wide one is shared by every viewer and every parallel test
lib.register_type(type)          // -> material_type_id, content-addressed; asserts two DIFFERENT types under one name
lib.acquire_type("pbr")          // -> optional<material_type_id>;  lib.get_type(id) -> material_type const&
lib.acquire(material)            // -> material_id, content-addressed; HERE every binding is validated against the type
lib.acquire("gold")              // -> optional<material_id>;  lib.get(id) -> material const&
sv::builtin_material::openpbr / openpbr_relief / pbr / unlit  // the names the builtins register under
                                                     // openpbr_relief: a tileable material; its `occlusion` is its relief's, which the tracer applies per direction
                                                     //   horizon_lo / horizon_hi: the sines of its relief's horizon in 8 tangent directions, 45 degrees apart from +t;
                                                     //   where bound they shadow light, environment and bounces below it, in place of the occlusion
                                 //   openpbr: OpenPBR's whole Surface parameter set — the type to author against
                                 //   pbr: glTF metallic-roughness, projected onto the same surface; unlit: emission only
                                 //   emission declared by openpbr (emission_color, emission_luminance) and pbr (emissive); unlit's reaches the camera alone
                                 //   openpbr also declares `alpha_cutoff`, its opacity cutoff (0 = off, glTF's MASK), and `occlusion`, its occlusion attribute (raster's ambient reads it, the tracer does not)
sv::default_material(lib)        // -> material_id — an unbound `pbr`; what a mesh naming material_id::invalid draws with
sv::set_acquire_material_library(provider)           // the context-style hook; {} clears it, the default registers the builtins
sv::set_acquire_shader_library(provider)             // the same shape for the SHADER library; the default registers sv's + sr's packages + DXC
sv::acquire_shader_library()     // -> result<slib::shader_library*>, process-wide — what a GENERATED permutation compiles through
sv::acquire_material_library()   // -> result<material_library*>, created once per process and shared

sv::resolve_material(type, material, mesh)           // -> resolved_material; the pure form
sv::resolve_material(lib, material_id, mesh)         // -> the same, resolving the id through the library
sv::resolved_material            // { material_type const*; material const*; vector<resolved_attribute>; hash128 permutation_key, parameter_key; }
sv::resolved_attribute           // { string_view name; attribute_format format; material_frequency frequency;
                                 //   span<byte const> constant; mesh_attribute_binding const* attribute;
                                 //   span<byte const> fallback_constant;  // what a sample beat — seeds its placeholder
                                 //   texture_sample_source const* sample; mesh_attribute_binding const* uv; }
                                 //   exactly one payload is live, `frequency` says which; `uv` rides along with `sample` and is never null when it isn't
sv::material_frequency           // material_type < material < mesh_instance < mesh_attribute < material_texture < mesh_texture_binding
```

**The enum order IS the precedence** — a value varying more finely beats one varying more coarsely, and `resolve_material` compares nothing else.
`is_final`, on a declaration or a binding, stops the walk there so no finer frequency overrides it — which is how a material refuses a mesh's roughness texture.
A `final` texture binding stops it even when its own sample was skipped, so the mesh's texture never wins by the back door.
A candidate that cannot be used is skipped rather than fatal: a mesh attribute at the wrong format, or a texture whose `uv_attribute` the mesh does not carry, simply loses its turn.
So every declaration resolves to something and a mesh carrying none of what a type asks for still draws.

**Resolution yields two keys.**
`permutation_key` covers only the SHAPE of the resolution, plus the type's hash — so gold and copper share one generated shader.
That shape is which rank won, the geometric frequency, the uv attribute, the sampler, and the read part of the channel swizzle.
`parameter_key` covers the resolved values (constant bytes, texture ids and the channels they are read through, each mesh attribute's hash and id).
It keys the per-instance slot they are written into.
Only a texture sample forces a second permutation, which is what makes "the shader stays the same" mechanical rather than aspirational.
Neither is what a shader cache is keyed on: `material_shader_key` folds `permutation_key` together with the options it is generated under, and a `scene_item::shader_key` is that.

Gotchas:

- **Every payload on a `resolved_attribute` BORROWS** — from the library, the material or the mesh.
  A resolved material must not outlive any of them.
- **Nothing is ever evicted from a library.** A `material_id` is written into GPU memory outliving its frame, so the ids have to stay meaningful; this is why it is not an `impl::lru_pool`.
- **`material::create` validates nothing** against the type, because it cannot see one.
  `material_library::acquire` is where a binding naming an undeclared attribute asserts.
- **A `material_type::shader` is an SGL FRAGMENT, not a shader.** It reads each signature attribute as an already-initialized local and assigns `surface`; the generator writes everything around it.
  SGL is the one portable form, so it is the only one: the same fragment shades on every backend the tracer runs on.

```cpp
// A custom type: one tint, lit like plaster, cut out where its opacity says.
auto signature = cc::vector<sv::material_signature_entry>();
signature.push_back(sv::material_signature_entry::of("tint", tg::vec3f(0.9f, 0.9f, 0.85f)));
signature.push_back(sv::material_signature_entry::of("opacity", 1.0f));
auto const plaster = lib.register_type(sv::material_type::create({.name = "plaster",
                                                                  .signature = cc::move(signature),
                                                                  .shader = "surface.base_color = saturate(tint)\n"
                                                                            "surface.specular_roughness = 0.8\n",
                                                                  // the fragment never reads it: the tracer does
                                                                  .opacity_attribute = "opacity"}));
```
- **An acquire creates the buffer and hands the payload to `ctx.stream`; it does not upload.**
  `ctx.stream` rides the copy queue and trades away `ctx.upload`'s automatic command-list wait, because that wait is what turns a big asset from slow into a stall.
  The buffer exists immediately, so a descriptor naming it is always valid; only its contents are in flight.
- **A record's state advances where the settle pass runs, never where the transfer finishes.**
  So `residency` is deterministic under test, and `record_pending_work` is what turns a landed transfer into a `complete` record.
- **A BLAS is built by the first trace that reaches its mesh**, through `acquire_blas`, never at upload: a mesh only ever rasterized never gets one.
  A test placing a mesh in a TLAS by hand builds it with `sv_test::blas_of`.
  A viewer calls it once per frame; anyone else calls `wait_for_pending_uploads`, and a test that traces what it just built must.
- **Priority is the transfer's, not a drain order**: `set_priority` at acquire — attributes (20) over geometry (10), so an attribute is up before the mesh indexing it draws.
  Dropping a transfer cancels it, which is what makes evicting a still-streaming mesh free.
- **A pending TEXTURE is substituted at the slot**, by a 1x1 seeded from `fallback_constant` — the factor the sample beat.
  The seed is pushed back through the sample's transform and swizzle, so a normal map's placeholder comes out (0.5, 0.5, 1) and decodes to the default normal.
  At the slot rather than by letting the sample lose to a coarser rank.
  Losing would flip the PERMUTATION when the texture lands, recompiling every affected mesh and restarting its accumulation mid-load.
- **A pending mesh is traced as the shared placeholder cube**, sized by the `bounds` its payload declared, shaded through the fallback hit group.
  Its instance record names the CUBE's vertices, since a hit recomputes the geometric normal from what the record points at.
  A pending mesh that declared no bounds is skipped instead — there is no honest extent to draw it at.
- **A permutation that did not compile is substituted, not fatal.**
  `material_shader_cache::acquire_fallback()` is a neutral hit group over an EMPTY signature, so it reads no per-instance block and can stand in for any material whatever that material's layout was.
  `pathtrace_routine` keys its pipeline on the SUBSTITUTED set, so the frame the real permutation lands the key changes and a new variant is built.
  A `pt_trace_desc` with no `fallback` keeps the old all-or-nothing behavior: one material still compiling makes the whole trace a no-op.
  Every routine reports what it bound through `stand_ins`, a `sv::stand_in_report`: a hash over the bound set, 0 for none, and whether a stood-in compile is still pending.
  The view folds the hash into its image's, so a material that failed for good converges over the stand-in, and one that lands restarts the image once.
  One still pending restarts the image every frame, so a mean of it never reads as converged.
- **A cutout is DATA, not code.** `material_type::opacity_attribute` names the attribute that is the opacity, and `opacity_cutoff_attribute` the optional threshold.
  One generic reader, `tracer.instance_opacity`, takes it straight out of the parameter block through the instance record's opacity fields, whatever the material.
  So a kernel that traces never recompiles for a material, and a fragment cannot compute opacity: writing `geometry_opacity` asserts.
  A permutation can cut out only where something other than the signature's own default supplied that attribute (`material_opacity::can_cut_out`).
  That is what becomes the instance's `opaque_override`, so a type that leaves it empty keeps the hardware's opaque path on every ray.
- **A sample transform splits the OTHER way from the swizzle.**
  Only *whether* there is one reaches `permutation_key`, since that decides whether the shader carries a multiply-add; the numbers live in the parameter block.
  So two materials differing only in a normal scale share one permutation, exactly as gold and copper do — and an identity transform costs neither a slot nor an instruction.
- **A channel swizzle forks both keys**: it is generated code, so it is in `permutation_key`, and a slot's placeholder texel sits in the channel it reads, so it is in `parameter_key` too.
  One metallic-roughness map still binds twice (`base_metalness` from `.b`, `specular_roughness` from `.g`) over a SINGLE upload, since a texture uploads once per content hash, whatever reads it.
  Only the selectors the declaration's `component_count()` reads enter the key, which is what makes identity swizzles hash identically.
  A `zero` / `one` selector cannot be spelled as a letter swizzle, so the generator widens it through the declaration's own type (`float3(texel.b, texel.g, 1.0)`).
- **Color space is part of `texture_data`'s `sg::pixel_format`**, and therefore part of its hash — so a texture bound as both sRGB and linear uploads twice.
  Rare, correct, and better than a per-sample decode flag that makes one resident texture mean two things.
- **`surface` is OpenPBR's parameter set** (`openpbr.surface`, `shaders/sgl/openpbr_closure.sgl`), not a metallic-roughness struct.
  Every type writes that one vocabulary, which is what lets the integrator evaluate a single layered BSDF whatever the material was authored as.
- **The generator emits `const sv_supplied_<name> = false/true` per attribute**, one constant per permutation.
  It separates "something supplied this" from "the declaration's default came through", which a fragment cannot tell and the tangent frame depends on:
  an unsupplied frame must fall back to the geometric one rather than trust the identity rotation, which points at object-space +z.

### Material data on the GPU — attributes, and the block a permutation reads

```cpp
m.attributes.acquire(mesh_attribute)   // -> attribute_id; uploads the bytes into a persistent buffer, keyed on attribute.hash
m.attributes.get(id)                   // -> attribute_record {buffer<byte> data; attribute_format format; attribute_frequency frequency; element_count; optional<value_summary> summary;}

m.acquire_instance(resolved, layout)   // -> instance_id, content-keyed on resolved.parameter_key; layout from generate_material_shader over `resolved`
m.get_instance(id)                     // -> instance_record {i32 size_bytes; vector<instance_slot> slots; buffer<byte> parameters; vector<byte> uploaded; u64 built_in, resident_in;}
m.contains_instance(id) / m.instance_count()
sv::instance_slot                      // { material_slot_kind kind; i32 offset, size_bytes; vector<byte> constant; attribute_id attribute; u32 element_stride; texture_id texture; }
m.build_instance_parameters(record)    // -> vector<byte> for THIS epoch; acquires every descriptor and texture index it writes

m.create_mesh(sv::mesh)                // -> resident_mesh const&, INTO the mesh's own cache; a repeat placement is a pointer compare, and it refreshes is_ready()
                                       //   geometry, every geometric attribute and every texture acquired, keyed by their hashes; no BLAS until a trace asks
                                       //   `bounds` comes from the mesh when it declared one (every glTF does), else from a scan of the positions
                                       //   a per_instance attribute uploads nothing — it is a constant, and its bytes ride along on the binding
m.acquire_scene_item(sv::resident_mesh)  // -> scene_item; the material resolved against the mesh, its permutation compiled, its block resolved
                                       //   material_id::invalid falls back to sv::default_material, so a mesh always draws
m.acquire_scene_item(sv::mesh)         // -> the same, from CPU bytes: create_mesh followed by the resolution above
                                       //   cached on the mesh: placing it again reuses the item until its content, a resident id or the material changes
m.describe_instance(cmd, mesh_id, instance_id)  // -> shaders::tracer::instance_record, the per-item record a hit reads by its instance id
                                       //   builds the block once per epoch, uploads it on cmd only if it changed, and mints all four indices
m.attributes_resident(instance_id)              // -> bool; until true the item shades through the fallback, binding no still-streaming attribute
sv::shaders::tracer::instance_record   // { param_buffer, param_offset, vertices, indices, base_vertex, first_index, link_mask, opacity…, placement } — generated from scene.instance, 116 bytes
```

A block holds, at the offsets `material_parameter_layout` names: a constant inline, an `sv::attribute_desc`
(`{bindless index, 0, element stride}`) per mesh-sourced attribute, and a bindless index per sampled texture.

Gotchas:

- **The bindless tables are module `tracer`'s binding `bindless`**, so their sizes are changed there and nowhere else.
  A sampled texture is acquired into `textures_2d`; geometry, attributes and parameter blocks into `buffers`.
- **Every index in a block is THIS EPOCH's**, never a pinned one — which is why a block is rebuilt per frame rather than cached across frames.
  Within an epoch it is built once, so a texture landing mid-epoch shows from the next one.
  That is what makes the access declaration correct by construction: nothing a hit reads reached the GPU without an acquire.
- **`describe_instance` must be called on the list that traces with it, and before `freeze()`** — it is where those indices are minted.
- **The block's bytes are the epoch's; its buffer is not.** The record owns a persistent buffer and re-uploads only when the bytes actually differ.
  A fresh transient buffer per frame would mint a new descriptor every frame, leaving the staging group permanently dirty.
  Every trace then re-mints the whole 8752-descriptor table, which exhausts the heap in seconds.
- **The layout and shader key must come from ONE `generate_material_shader`** over that same resolved material, or the block is filled at offsets the shader does not read.
- **A sampled texture must already be resident** — a `texture_id` on a mesh is one the caller acquired.
- **The block is zero-filled first**, so alignment padding is stable and one material does not upload as two different blobs.
- **`vertices` and `indices` name the central pools, and `base_vertex` / `first_index` the mesh's range of them.**
  The indices are relative to `base_vertex`, so `material.triangle_corners` hands back the numbering per-vertex attributes use, and `material.position_of` adds the base.
- **The instance, light, camera and frame records are generated from module `tracer`**, so there is no C++ copy to keep in lockstep; fill them field by field, since they have no defaults.

### Material shaders — one permutation, generated

`material/shader_generator.hh`; modules `material`, `openpbr` and `tracer` (shaders/sgl) are the hand-authored half it is written against.

```cpp
sv::generate_material_shader(resolved, opts = {})  // -> generated_material_shader {string source, shade_source, raster_source; layout; material_opacity opacity; material_emission emission; hash128 key;}
sv::material_emission            // { material_emission_factor color, scale; } — where a declared emission lives; declares()
                                 //   a factor is material_opacity's fields for one value (kind none|constant|attribute|texture), its swizzle as `channels[3]`
                                 //   the generator writes `surface.emission_* = max(0, ...)` after the fragment from the declared attributes
                                 //   raster_source: `@pixel fun sv_raster`, the same body over module raster; empty for a quadric permutation
sv::material_opacity             // { kind (none|constant|attribute|texture); offset, uv_offset, frequency, channel, sampler, transform, cutoff }
                                 //   where the cutout opacity lives in the parameter block; o.can_cut_out() -> kind != none
sv::place_instance_record(record, tlas_instance, opacity)  // writes the placement rows and the opacity fields describe_instance leaves to the trace
sv::palette_index(sampler)       // -> u32, the palette sampler as a number: filter * 9 + address_u * 3 + address_v
                                 //   source: `hit_group sv_material for path_rays`, one SGL file slib::compile_hit_group takes
sv::sgl_palette_sampler(sampler) // -> "palette_<mag filter>_<u>_<v>", module tracer's static sampler a texture of that state is sampled through
sv::sgl_type_of(format)          // -> "float" / "float3" / "uint2" / ...; EMPTY for a format the generator does not support
sv::material_shader_options      // { geometry_kind kind = triangles; } — a triangle group, or a procedural one with the quadric intersection
sv::material_shader_key(permutation_key, opts)  // -> hash128 — what `g.key` is, without generating anything

resources.shaders                // the cache a viewer uses: gpu_resource_manager owns one, compiling for its context
sv::material_shader_cache::create(&ctx)   // one hit group per permutation; a null ctx makes every permutation's hit group an error
cache.acquire(resolved, kind = triangles) // -> material_permutation const& {hash128 key; layout; geometry_kind kind; material_opacity opacity; material_emission emission; hit_group; string source;}
p.hit_group                      // -> shared_async<vector<sg::hit_shader>>, COLD: one hit shader per ray type, which pathtrace_routine starts
cache.acquire_fallback(kind) / acquire_quadric_fallback()  // the neutral permutation of each kind, over an EMPTY signature
cache.find(shader_key)           // -> material_permutation const*, null if nothing acquired it;  cache.count()
sv::material_parameter_layout    // { vector<material_slot> slots; i32 size_bytes; } — the per-instance block, 4-byte aligned
sv::material_slot                // { string name; material_slot_kind kind; i32 offset, size_bytes; attribute_format format; i32 attribute_index; }
sv::material_slot_kind           // constant | attribute_descriptor (an sv::attribute_desc) | texture_index (a u32 into the 2D table)
```

The generated hit group joins modules `material`, `openpbr`, `tracer` and, for quadrics, `quadric`, then holds, in order:
a `const sv_supplied_<name>` per attribute, a `fun sv_attribute_<name>(ctx)` per attribute — a parameter-block load, a barycentric interpolation, or a uv sample —
and beside it a `fun sv_<name>_at(ctx, at: float2)`,
then `sv_parallax(ctx, g)`, then `sv_evaluate_material(ctx)`, which binds each attribute to an immutable local and runs the type's fragment, and the stages over it.
**A fragment may resample an attribute at a uv of its own** through `sv_<name>_at`: same texture, swizzle and transform, at the uv it passes.
An attribute that did not resolve to a texture returns its value from it, so the fragment compiles whatever the resolution was.
That is how a type projects maps the mesh has no uvs for, such as a triplanar blend, and how a relief marches its height.
Sample before branching on anything per-pixel: the raster pixel stage lets derivatives pick the level, and SGL rejects a sample in non-uniform control flow.
`g.key` is `material_shader_key(resolved.permutation_key, opts)`: the resolution's shape AND the geometry it is spelled for.
Two calls agreeing on that pair generate byte-identical source, and nothing else may share their cache entry.

Gotchas:

- **The layout is the contract, and both sides read it.** The shader loads slot `offset`; the CPU fills slot `offset`.
  Nothing recomputes it independently, which is why it comes back with the source rather than being derivable.
- **A sampled attribute takes TWO slots** — the texture index, and the `sv::attribute_desc` for the uv set it samples through, named `"<attribute>.uv"`.
- **The geometric frequency is part of the permutation**, so a descriptor carries one stride and the generated code emits the index math.
- **A sample names its level, 0** — a ray tracing hit shader has no derivatives to pick a mip from.
  The raster pixel stage is the one spelling that does not: it has derivatives, so it samples the same palette at the level they pick.
  Its cutout is not one of its loads: `raster.is_cut` reads `tracer.instance_opacity`, at level 0, since a box-filtered mip averages a cutout away.
- **A traced spelling marks every bindless index `nonuniform`**, because it varies per instance within a wave.
  The raster pixel spelling marks none: its instance is `raster.varyings`' `@per_draw` member, the same across the draw.
- **Scalars and vectors of f32 / i32 / u32 only.** A matrix or a narrow / 64-bit scalar asserts rather than emitting code that will not compile.
- **Each load is a function of its own**, so an attribute may be named `params`, `desc` or `uv` — the fragment shares its scope with the attribute names, `surface` and `ctx`, and nothing else.
  `sv_` is the generator's prefix: `sv_attribute_*`, `sv_supplied_*` and the material function.
- **An attribute name is pasted in as a local**, so `material_type::create` rejects one that is not a plain identifier or is a keyword or builtin type.
  So is one naming a module a hit group uses, one starting with `sv_`, and `surface` / `ctx`.
  Rejected rather than sanitized: the type's own fragment is written against the declared name.
- **A generated permutation does not hot-reload on a module edit** — the key hashes the resolution and the geometry kind, not the modules' contents.
- **A texture samples through a fixed palette**, never through per-permutation samplers.
  Module `tracer`'s `binding bindless` declares one static sampler per magnification filter and address mode of each axis.
  It sits beside the tables because every pipeline that samples a material lists that group, and sg allows no fourth.
  The palette keeps a sampler's magnification filter for all three, minification and between levels included; `sgl_palette_sampler` says what else it drops.
- **A hit samples through its ray cone's footprint** (`material.texture_gradients`): an ellipse on the face, as two axes in barycentrics (`shading_context::footprint_a`, `footprint_b`).
  Each texture maps them through its own uv edges to `grad_x` and `grad_y`, and the linear palette samplers filter 16:1 anisotropically.
- **`render_settings::expected_samples_per_pixel`** narrows a primary's footprint by 1/sqrt of it, held at an eighth, as pbrt-v4 does.
  An image that averages many jittered samples is filtered by them already.
  The cone starts a pixel's angle wide (`frame_constants::pixel_spread`) and widens at each bounce by the lobe it left along; emission and opacity stay at level 0.

## Content

Meshes, quadrics, drawings and loaded assets, and the managers that hold them.

### Mesh authoring — geometry + what a material reads

A mesh exists in two forms, and both are first-class.
`sv::mesh` is what a caller holds — pinned payloads plus whatever resources they have been given, and `is_ready` says whether those arrived.
`sv::resident_mesh` is that mesh once it is nothing but ids, which is what the renderer consumes.
`gpu_resource_manager::create_mesh` is the one-way bridge, and `scene_ref::add_mesh` takes either.
See [docs/asset-loading.md](docs/asset-loading.md) for why the split is there.

One header per part — `mesh.hh` pulls in `triangle_geometry.hh`, `mesh_attribute.hh`, `mesh_flags.hh`, `mesh_texture.hh` and `resident_mesh.hh`.

```cpp
sv::mesh                         // what a caller builds and holds — pinned payloads, plus what they have been turned into
                                 //   { string name; triangle_geometry geometry; vector<mesh_attribute> attributes; affine_transform3f transform;
                                 //     material_id material; mesh_flags flags; vector<mesh_texture> textures; optional<aabb3f> bounds;
                                 //     mutable impl::mesh_gpu_slot cache; }
                                 //   `bounds` empty means "nobody said"; a glTF import fills it from the accessor's own min/max, touching no payload byte
m.is_ready()                     // -> bool; did its resources reach the GPU, AS OF the last time it was placed. false for one never placed
m.cache                          // { void const* manager; resident_mesh resources; bool ready; } — manager is identity only, never dereferenced
sv::resident_mesh                // the same mesh once it is nothing but ids — what the renderer consumes, and rarely named by a caller
                                 //   { string name; mesh_id geometry; vector<mesh_attribute_binding> attributes;
                                 //     affine_transform3f transform; material_id material; mesh_flags flags; vector<mesh_texture_binding> textures;
                                 //     optional<tg::aabb3f> bounds; isize triangle_count, vertex_count; }
sv::mesh_attribute_binding       // { string name; attribute_format format; attribute_frequency frequency; attribute_id attribute;
                                 //   pinned_data<byte const> value; hash128 hash; } — `attribute` is invalid at per_instance, where `value` carries the element
sv::mesh_attribute_binding::of(a, id)  // -> the binding for an already-uploaded mesh_attribute; id must be invalid exactly at per_instance
m.is_visible()                   // -> bool (flags.has(mesh_flag::visible)); on both forms, and the rest of a mesh is plain public data
sv::triangle_geometry            // { pinned_data<pos3f const> positions; pinned_data<u32 const> indices; hash128 hash; } — raw or indexed, one type
sv::triangle_geometry::create_from_triangles(triangles)            // -> from a range of tg::triangle3f; the pin is reinterpreted onto the positions, never copied
sv::triangle_geometry::create_from_indexed_triangles(pos, indices) // -> 3 indices per triangle, each < positions.size()
geometry.with_previous_positions(previous)  // -> the same, having been at `previous` last frame, one per vertex: a deforming frame mesh's motion vectors
                                 //   opt-in: without it the mesh counts as still; read for mesh_lifetime::frame alone, and no part of the hash, so it restarts nothing
                                 //   place it without them once it rests, or it goes on reporting its last motion
g.is_indexed() / g.is_empty() / g.vertex_count() / g.triangle_count()  // triangle_count follows the index buffer when there is one
sv::triangle_data::from(g) / sv::indexed_triangle_data::from(g)    // -> the mesh_manager payload, same hash, sharing the pin (asserts on the wrong layout)
sv::mesh_attribute               // { string name; attribute_format format; attribute_frequency frequency; pinned_data<byte const> data; hash128 hash; }
sv::mesh_attribute::create(name, frequency, elements)       // -> mesh_attribute; format deduced from the element type, bytes pinned + hashed
sv::mesh_attribute::create_value(name, x)                   // -> a per_instance attribute of exactly one element — what a per-mesh material input is
a.element_count() / a.elements_as<tg::vec3f>()              // -> isize / span<T const> (asserts if T is not what format names)
a.holds<T>() / a.value_as<T>()                              // -> bool / T; holds<T>() is what a material asks first, value_as reads the per_instance element
sv::scalar_type                  // i8 i16 i32 i64 | u8 u16 u32 u64 | f32 f64 | boolean (1 byte, 0/1) — the complete set; scalar_type_size(t) -> i32 bytes
sv::attribute_format             // { scalar_type scalar; int dim0, dim1; } — scalar + dimensionality, so every scalar/shape combination exists
                                 //   dim0 alone is a vector's component count; for a matrix dim0 is its rows and dim1 its columns
attribute_format::of_scalar(s) / of_vector(s, dim) / of_matrix(s, rows, cols)  // both dims in 1..4; of_matrix is column-major, matching tg::mat<C, R, T>
f.size_bytes() / f.component_count() / f.is_scalar() / f.is_vector() / f.is_matrix()
sv::attribute_format_of<T>       // the format of an element type — scalars and tg vec / pos / comp / mat over them
sv::attribute_frequency          // per_instance (exactly 1 element, create asserts) | per_vertex | per_corner (3 per triangle, in triangle order) | per_triangle
                                 //   per_edge is RESERVED and create asserts on it
sv::mesh_flag / sv::mesh_flags   // visible | casts_shadow | receives_shadow (cc::flags); mesh_flags_default is all three — the EMPTY set draws nothing
sv::texture_sample_source        // { texture_id texture; string uv_attribute; sg::sampler sampler; channel_swizzle swizzle; sample_transform transform; }
                                 //   everything a sample needs but what it is FOR
sv::mesh_texture_binding         // { string name; texture_sample_source source; } — a sample offered under the attribute name it fills
sv::texture_sample               // the CPU counterpart: texture_data instead of an id, everything else the same
sv::mesh_texture                 // { string name; texture_sample source; } — what an sv::mesh carries, so it needs no device either
sv::texture_channel              // r | g | b | a | zero | one — where ONE component of a sampled attribute comes from
sv::channel_swizzle              // { texture_channel components[4]; } — four selectors; only the first component_count() are ever read
channel_swizzle::of(c0, c1, c2, c3) / ::of_channel(c)  // the tail keeps the identity; of_channel is the scalar case (roughness out of `.g`)
z.is_identity(component_count)   // -> bool; the unread tail cannot make it false, which is what canonicalizes the permutation key
sv::sample_transform             // { tg::vec4f scale, bias; } — value = texel * scale + bias, per component, AFTER the swizzle
sample_transform::of_signed_normal(xy_scale = 1)  // [0,1] read as [-1,1], with glTF's normalTexture.scale folded in
sample_transform::of_strength(s) // s * texel + (1 - s) — glTF's occlusionTexture.strength
t.is_identity(component_count)   // -> bool; only the read components count, exactly as with the swizzle
sv::material_id                  // thin handle naming ONE material definition, minted by material_library::acquire
```

The material is what gives the three lists their meaning: it decides which attribute names it samples, which texture slots it binds, and how the flags change what it emits.
Per-mesh values are attributes too, at `per_instance` — one list, so a renderer can pack every instance's values into one buffer and index it by instance.
So a mesh may carry data no material uses and miss data another would want — a material falls back rather than failing.
The mesh offers no by-name lookup, deliberately: a material resolves the names it wants once, into whatever binding table it draws from, rather than scanning strings per draw.
Copying a mesh shares the pinned payloads (a refcount bump), so passing one around is cheap.
Nothing renders either form directly: the renderer consumes `sv::scene_item` (ids into the managers), and `acquire_scene_item` is the bridge.
`sv::resolve_material` runs against the GPU form, since that is the one whose attributes and textures are already named by id.
The seeds behind every content key live in `impl/content_hash.hh`, so a geometry and the payload it is uploaded as agree on one key instead of caching the same bytes twice.

### Quadric authoring — analytic spheres and tubes

```cpp
#include <shaped-viewer/scene/quadric_set.hh>

sv::quadric3                     // a quadric surface: the 10 entries of the symmetric 4x4 Q, as {diag, off_diag, linear, constant}
sv::quadric3::sphere_about_origin(r)           // -> |p|^2 - r^2
sv::quadric3::cylinder_about_origin(axis, r)   // -> the infinite cylinder about the origin along unit `axis`
sv::quadric3::cone_about_origin(axis, slope)   // -> the DOUBLE cone apexed at the origin; a slab is what keeps one nappe
sv::quadric3::slab(axis, offset, half_height)  // -> (p.axis - offset)^2 - h^2; the clipper that makes a cylinder finite
q.evaluate(p);  q.gradient(p);   // p is the DISPLACEMENT from the primitive's origin, not a world position

sv::quadric_primitive            // { pos3f origin; quadric3 surface; quadric3 clip; u32 flags; aabb3f bounds; } — 96 bytes on the GPU
sv::quadric_primitive::flag_emit_clip_surface  // draw the CLIPPER's surface too — a cylinder's caps, a hemisphere's floor
sv::quadric_primitive::create_sphere(tg::sphere3f)                       // unclipped
sv::quadric_primitive::create_cylinder(tg::segment3f, radius, capped=false)  // false is an OPEN tube; the box is the same either way
sv::quadric_primitive::create_cone(base_to_apex, base_radius, capped=true)   // base disc at pos0, tip at pos1; `capped` draws the disc
p.admits(set_space_p);  p.normal_at(set_space_p);  p.emits_clip_surface()   // NOT world space — the set's
sv::intersect(prim, ray, t_min, t_max)         // -> optional<quadric_hit>; the CPU reference the shader mirrors
sv::capsule_primitives(segment, radius)        // -> fixed_vector<quadric_primitive, 3>: the cylinder, then a sphere at each end
sv::line_primitives(segment, style)            // -> fixed_vector<quadric_primitive, 3>: 1 for flat/open ends, 3 for round
sv::arrow_primitives(segment[, style|shaft_radius])  // -> fixed_vector<quadric_primitive, 2>: the shaft, then the head

sv::arrow_style                  // { float shaft_radius, head_radius, head_length; } — ABSOLUTE, defaults = for_length(1)
sv::arrow_style::for_shaft_radius(r)   // head 2.5x that radius and 3x its own, so the tip angle is fixed at atan(1/3)
sv::arrow_style::for_length(len)       // = for_shaft_radius(0.02 * len)

sv::line_ends                    // round (hemisphere each end, 3 prims) | flat (the clipper's planes, 1) | open (nothing, 1)
sv::line_style                   // { float radius = 0.01f; line_ends ends = line_ends::open; } — ABSOLUTE, like arrow_style

sv::quadric_set                  // the batch a caller builds and holds — the quadric counterpart of sv::mesh
set.add_sphere(tg::sphere3f);  set.add_line(segment, style | radius);  set.add_capsule(segment, radius);  set.add(primitive)
set.add_cone(base_to_apex, base_radius, capped=true)
set.add_arrow(segment);  set.add_arrow(segment, shaft_radius);  set.add_arrow(segment, style)   // 2 primitives: shaft, head
set.clear();  set.reserve(n)
set.primitives();  set.primitive_count();  set.hash();  set.bounds();  set.is_ready()
set.name;  set.attributes;  set.transform;  set.material    // one material per batch; per-primitive variation is an attribute

sv::resident_quadric_set         // that batch as resources: a quadric_set_id, bound attributes, transform, material, summary
```

```cpp
auto set = sv::quadric_set();                       // built once: add() folds the bounds; the hash is one pass, on demand
for (auto const& v : mesh.vertices()) set.add_sphere(tg::sphere3f(v, 0.02f));
for (auto const& e : mesh.edges())    set.add_line(tg::segment3f(e.a, e.b), 0.008f);   // OPEN by default — the vertex spheres cover the joints
set.material = steel;

f.add_scene().add_quadrics(set);                    // -> sv::quadric_ref; uploads nothing when unchanged

auto s = f.add_scene();                             // or, for a handful:
s.add_sphere(tg::sphere3f(p, 0.02f), steel);        //   into a frame-owned batch per (view, layer, material),
s.add_line(tg::segment3f(a, b), 0.008f, steel);     //   flushed once before the frame is flattened
s.add_line(tg::segment3f(a, b),                     //   ...or with the ends named
           {.radius = 0.008f, .ends = sv::line_ends::round}, steel);
s.add_cone(tg::segment3f(base, tip), 0.05f, steel); //   base disc at pos0, tip at pos1
s.add_arrow(tg::segment3f(a, b), steel);            //   sized to its own length
s.add_arrow(tg::segment3f(a, b), 0.01f, steel);     //   ...or to a fixed shaft, so only LENGTH varies across arrows
```

#### tg objects by their parts (`scene/tg_objects.hh`)

Any tg object takes part by what it has — `vertices()`, `edges()`, `faces()`; a triangle or quad is its own face; any scalar, `aabb3i` included.

```cpp
sv::vertex_style                 // { float radius = 0.02f; }
sv::edge_style                   // { radius = 0.01f; optional vertex_radius (unset = radius: exactly round joints); bool vertices = true; line_ends ends = flat; }
                                 //   vertices: a sphere on each of the OBJECT's vertices, once each, and open tubes; without: `ends` closes each tube

set.add_edges(box, style);       // -> isize primitives appended (aabb: 12 tubes + 8 joints), so a per-primitive attribute can follow in step
set.add_vertices(tet, style);    // -> isize; also add_edges(span<segment3f>, span<pos3f> joints, style) / add_vertices(span<pos3f>, style)
sv::triangle_geometry::create_from_faces(obj_or_range)  // the faces as a raw triangle list, wound as tg winds them

s.add_faces(box, surface);                              // -> faces_ref; one mesh per (view, layer, material) when the frame ends
s.add_edges(box, {.radius = 0.02f}, ink);               // -> edges_ref
s.add_vertices(box, {.radius = 0.05f}, accent);         // -> vertices_ref
s.add_edges(frustum).radius(0.04f).material(accent);    // drawn at the flush, so the ref still restyles it this frame
```

**`add` is the only mutator** — the named factories all funnel through it, and `add(quadric_primitive)` takes a record the factories do not cover.
That is what makes "equal contents give equal hashes" a property of the type rather than of the caller.
The hash is one pass over the primitive span, taken on the first `hash()` after a mutation and cached, so a set filled once and placed every frame hashes once.
It is order-SENSITIVE without arranging for it, because the byte range IS the primitive order, which is what a hit's primitive index reads.
The bounds fold alongside it and stay OUT of the identity, as do the name, the material and the transform — so recoloring or re-placing a million-primitive batch re-uploads nothing.

**The primitives live in the SET's space**, and `transform` places that space in the world.
A non-uniform placement turns its spheres into ellipsoids at no cost, because a general quadric is closed under an affine map where a typed sphere would not be.

**An arrow spans EXACTLY the segment it is given**, head included — the head comes out of that length rather than past its end, so an arrow between two points measures the distance between them.
A head at least as long as the arrow is clamped to it and the shaft is dropped, which is what keeps a vector field's shortest arrows from turning inside out.
The overload is the whole difference between the two readings: `add_arrow(s)` is proportional, and `add_arrow(s, r)` fixes the thickness so that length is the only thing an arrow's size encodes.

**A capsule is not a quadric** — its surface is piecewise — so a round-capped edge is three primitives.
Where the joints already carry vertex spheres, the default `open` end is exact there rather than an approximation.

**There is ONE frequency set and a geometry admits the subset its own primitives number**, which is what lets one material definition generate one shader body for both.
A batch numbers its primitives and nothing else, so it admits `per_instance` and `per_triangle`.
The latter means "one value per element of the primitive stream, indexed by the hit's primitive index" — a triangle for a mesh, a quadric for a batch.
The two geometries differ in the PREAMBLE that builds the shading context, and in nothing the material fragment reads.
A frequency the geometry cannot number loses to the coarser rank like any other unusable candidate.
The texture ranks are unreachable on a quadric, because a sample needs a uv and a general quadric has no surface parameterization.

**A batch is one material.**
The underlying API takes a range of quadrics sharing one; per-quadric *parameters* are had by being bucketed into several batches, which the immediate calls already do.
Anything finer than one value per primitive is a question about materials rather than frequencies.
A gradient along a tube would be a material taking two parameter sets; it is deliberately not built.

**The clipper has a surface of its own.**
The solid is {surface <= 0} AND {clip <= 0}, so a ray meets up to FOUR candidates — two roots of each quadric — and each counts only where it lies inside the other's interior.
That is where a cylinder's end caps and a hemisphere's floor come from, and it makes an open tube and a capped one one record with one bit different.
**The box bounds the solid and never the visible part of it**: toggling that bit must not move it, or the same geometry becomes two resources and a dropped hit a silent hole.

See [docs/quadrics.md](docs/quadrics.md) for the design.
`examples/quadric-gallery.cc` shows what the representation reaches — cones, ellipsoids and hyperboloids as well as spheres and tubes.
`examples/quadric-arrows.cc` is the arrow API, and the difference the sizing overload makes across a row of them.
`examples/mesh-structure.cc` is it in practice; `examples/mesh-structure-dense.cc` is the same code at 40,962 primitives in one batch.

### Drawings — 2D vector content, built once and instanced ([docs/canvas.md](docs/canvas.md))

```cpp
#include <shaped-viewer/drawing/drawing.hh>     // + drawing/instance.hh
auto d = sv::drawing();                          // ordered filled layers, its own units, y DOWN, no device
d.add_fill(path, {.color = srgb_rgba, .rule = sr::slug_fill_rule::nonzero});   // sv::path = sr::slug_path; a fill closes it
d.add_stroke(sv::path::polyline(pts), {.color = c, .width = 2, .cap = sr::stroke_cap::round, .dashes = {6, 4}});
d.add_drawing(badge, {.at = tg::pos2f(8, 8), .scale = 24, .tint = c});   // a COPY of badge's layers under a frame_2d
auto set = sv::drawing_set();                    // the value you keep, like sv::mesh; hashed whole, acquired whole
auto const arrow = set.add(d);                   // sv::drawing_id, its index in the set
scene.add_drawing(set, arrow, {.at = p, .x_axis = e, .y_axis = n, .scale = 1, .tint = c});   // 3D, world units; drawn AFTER the trace
scene.add_decal(set, logo, {.at = p, .x_axis = r, .y_axis = down, .scale = 2, .depth = 0.5f});   // TRACED: paints base color at hits
// projected along x_axis × y_axis (away from its reader) to `depth` each side; only the side facing the projector, any winding
auto canvas = f.add_canvas();                    // appends a 2D layer each call — keep the handle
canvas.add_drawing(set, arrow, {.at = tg::pos2f(16, 16), .scale = 48, .from = sv::corner::bottom_right});   // logical pixels
canvas.add_drawing(d, {...});                    // a lone drawing: an implicit one-element set
// point (x, y) lands at at + scale * (x * x_axis + y * y_axis); the axes are FREE (stretch, shear)
// from a right/bottom corner, `at` is where the drawing's FAR edge sits in from that edge
canvas.add_text("fps 144", tg::pos2f(16, 16), {.size = 14, .color = c});   // logical px; + an instance_2d overload (corners, axes)
scene.add_text("+X", {.at = p, .x_axis = r, .y_axis = down}, {.size = 0.1f});  // world units: SET the size
scene.add_annotation(p, "inlet", {.side = sv::annotation_side::automatic, .offset = {32, 28},
                                  .leader = {.shape = sv::leader_shape::elbow}, .occluded = sv::annotation_occluded::hidden_line});
// a label flat on screen at world point p, logical px; placed every frame; hidden by the GPU at the anchor's pixel
// occluded: hidden_line (box stays, marker hollow, leader dashed) | hide | show (e.g. a center of mass inside the part)
auto const mono = sv::font::from_bytes(pinned).value();   // TrueType only; keyed by the file's hash
sv::default_font();                              // the OS's UI font, loaded once; null where there is none
// resources.drawings: sv::drawing_manager, an lru_pool over atlas pages (512 rows, 4 pages; the LRU page empties)
// decals live in its one decal_atlas(), since a trace binds one; it empties when full unless drawn from this frame
// a placement carries its page; a layer's job draws once per run of placements sharing a page, in their order
// glyphs reach the GPU as glyph_set(font, g): 64 consecutive glyph ids per set, compiled on first use
```

### Asset loading — a file into `sv::mesh`

babel reads the formats; sv turns a parsed document into things a view can draw.
The loader holds **no device and opens no file**, which is what buys loading on a worker, loading before a viewer exists, and testing the importer with nothing attached.

```cpp
sv::asset_loader(config)         // neither movable nor copyable; the config owns its hooks
loader.load("car.glb")           // -> result<asset_data>; format from the extension, bytes through the resolver
loader.load(pinned, fmt, name, base_uri)   // the same from bytes in hand; base_uri is what the document's relative uris join against
// glTF's normalTexture (with its scale) and occlusionTexture (with its strength) both import as sample transforms
loader.load(babel::gltf::data)   // an ALREADY-PARSED document — no re-read for a caller who parsed it themselves
loader.load(babel::obj::data) / loader.load(babel::stl::data)
loader.load(babel::fbx::data, name, base_uri)   // read it with {.triangulate = true}; base_uri is what texture file names join against
loader.load_async(uri)           // -> sv::asset; fetch + parse + import off this thread, the LOADER must outlive it
                                 //   on the web, with no resolver installed: fetched over the page's fetch, relative to the page
sv::asset_format_of_uri(uri)     // -> optional<asset_format>; gltf | obj | stl | fbx

sv::asset                        // a load in flight; move-only; dropping it mid-load WAITS for the worker to leave the loader
a.poll()                         // -> bool; collects a landed load and mints its materials — never blocks, call it per frame
a.wait()                         // -> bool; drives the load on THIS thread, then collects
a.is_ready() / a.has_error() / a.error()
a.data() / a.meshes() / a.issues()   // an empty asset until it lands, so a frame loop needs no branch

sv::asset_loader_config          // { material_library* materials; uri_resolver_provider resolve;
                                 //   unique_function<bool(string_view)> include_mesh; bool import_materials, import_textures;
                                 //   unique_function<material_id(string_view)> material_override; bool flatten_hierarchy;
                                 //   tangent_frame_options frames; fbx_material_convention fbx_materials = phong; }
sv::fbx_material_convention      // phong (FBX's own reading) | orca_metal_rough (NVIDIA ORCA / Falcor: SpecularColor packs occlusion, roughness, metalness)
sv::tangent_frame_options        // { bool prefer_file = true; frame_generation generate = none; angle_f crease_angle; float weld_epsilon; }
sv::frame_generation             // none (let the geometric fallback answer) | smooth | crease  — only `none` is implemented

sv::asset_data                   // { string name; vector<mesh> meshes; vector<asset_material> materials;
                                 //   vector<asset_node> nodes; vector<asset_light> lights; vector<asset_camera> cameras; vector<string> issues; }
sv::asset_camera                 // { string name; camera camera; } — always world-placed; fov and near from the file, the aspect left to the view; perspective only
a.find_mesh(name) / a.meshes_with_material(name) / a.material(name)   // -> mesh const* / vector<mesh const*> / material_id
a.override_material(name, id)    // -> isize, how many meshes moved; rewrites the SLOT's meshes
a.bounds()                       // -> optional<aabb3f> in world space — what a camera frames
sv::asset_material               // { string name; material_id material; vector<i32> meshes; } — name is the FILE's, meshes are the slot's
sv::asset_node                   // { string name; i32 parent; affine_transform3f transform; i32 first_mesh, mesh_count; i32 first_light, light_count; }

// the resolver seam — nothing in the importer opens a file
sv::uri_resolver                 // function_ref<result<pinned_data<byte const>>(string_view)> — the borrowed, per-call form
sv::uri_resolver_provider        // the owning form a hook and a config hold
sv::set_resolve_uri(provider)    // process-wide; {} restores the filesystem default
sv::resolve_uri(uri)             // -> the hook's answer, or impl::resolve_uri_from_filesystem
sv::filesystem_resolver(opts)    // -> uri_resolver_provider over the filesystem default; {.max_file_bytes = 4 GiB}, regular files only
```

Gotchas:

- **`load_async` runs on whatever scheduler `cc::async` was given.** With none installed nothing progresses until `wait` drives it — the same degradation every other async here takes.
- **Minting an import's materials happens in `poll`, on the calling thread**, not inside `load_async`'s stages.
  That is why `poll` is a call and not a query: it is where the import's material *definitions* become ids.
- **`is_ready` is whole-asset, not structure-first.** The mesh list arriving ahead of the payloads needs a mesh whose geometry has not been read, which `create_mesh` has no form for yet.
  What does arrive progressively is the upload, which the managers stream.
- **Textures ride on the MESH, not the material.** An imported map travels as `mesh_texture` (pixels), because a material binding would need an already-minted `texture_id` and therefore a device.
  The frequency chain makes that the finer rank anyway, so a mesh texture wins over the material's factor exactly as an authored one does.
- **`asset_material` owns its meshes, and that is what `override_material` rewrites.**
  `material_library` is content-addressed, so two of a file's materials bound identically come back as ONE id — overriding by id would move both.
- **Material names are namespaced by the asset** (`"car.glb/glass"`) in the library, since name lookup there is last-wins.
  `asset_material::name` keeps the file's own.
- **`import_materials = false` imports no textures either**: a map with no material to bind into is noise, and the fallback `pbr` material declares different attribute names.
- **A successful load with a non-empty `issues` is the normal case.** Check it before concluding you got everything the file described.
- **glTF today maps the core metallic-roughness set plus emission.** babel does not interpret the `KHR_materials_*` extensions yet, so transmission, ior, clearcoat and sheen do not cross.
- **glTF and FBX lights cross as `asset_data::lights`** — `{ id, light, optional range }`, world-placed like the meshes: `for (auto const& l : a.lights) scene.add_light(l.id, l.light);`
  `id` is the file's name, `name##i` when shared, or `light##i` when empty (bumped past any name already taken); `range` is kept but not honoured, and says so in `issues`.
  Ids are unique within one asset only: placing it twice in a layer asserts on the duplicate unless each placement sits under its own `f.scoped_id(...)`.
  Unflattened, a light sits at its node's local transform and `asset_node::first_light` / `light_count` say which node placed it.
  A file of nothing but lights imports fine: an asset is empty only with neither meshes nor lights.
- **EVERY glTF mesh crosses, and `scene` / `default_scene` are ignored.**
  Which arrangement a file called default is a decision about what the caller wanted, and honouring it would drop meshes `find_mesh` is then asked for and cannot answer.
  A mesh no node places is imported at the origin, with an issue; the node tree is still recorded on `asset_data::nodes`.
  A hierarchy deeper than 256 stops descending, with an issue.
- **`.mtl` is not read**, so an OBJ import carries geometry plus material names only — each name mints an unbound `openpbr` material so the slot exists to be overridden.
- **An STL is one mesh of raw triangles**, with no material and no attributes.
  Its per-facet normals are dropped on purpose: the hit shader derives the geometric frame from the triangle, so a per-triangle normal could only ever match it.
- **An FBX import lands in sv's convention** — meters, +Y up, right-handed — whatever axes and unit the file declared, through one transform at the root of every placement.
- **FBX materials hang off the NODE**, so meshes split per (node, material slot): `"lamp.0"`, `"lamp.1"`, each instance free to draw a slot with its own material.
  The geometry of one FBX mesh is built once per slot and shared by every instance, which content hashing makes one upload.
- **Which material reading an FBX gets is asked for, never detected** (`fbx_materials`): nothing in a file says that its SpecularColor map is ORCA's packed one.
  An ORCA packed specular map that does not decode leaves metalness 0 and roughness 0.5 rather than the SpecularColor constant.
- **FBX textures are fetched beside the document**: by their relative name (backslashes made portable), then by their bare file name.
  A texture name is a raw file path, never a uri: one holding `:`, opening with `//`, climbing with `..` or naming a Windows device is never asked for as written.
  Its bare file name still is when that is safe, and `%` is escaped.
- **A hidden FBX node (`Visibility` 0) places nothing, and nor does anything under it**: it is helper or proxy geometry.
- **An FBX base color whose alpha drops below 1 anywhere becomes a cutout at 0.5.**
- **An FBX material with a normal map gets tangents generated along its uv layout**, when the file carries normals and `prefer_file` is on.
- **FBX light intensities have no unit.** They are taken one-to-one as candela or lux, and a caller rescales.
  A decay other than quadratic is an issue.
- **`generate` beyond `none` is not implemented.**
  What lands is `prefer_file`: glTF NORMAL + TANGENT, and FBX's normals and tangents, become a `tangent_frame` + `tangent_handedness`.
  A normal with no tangent gets an arbitrary perpendicular one, which is fine for everything but anisotropy and normal mapping.
  The exception is an FBX mesh under a normal-mapped material, which gets uv-aligned tangents generated.

### Resources by id — the managers

```cpp
sv::gpu_resource_manager::create(ctx, cfg)  // named ctor; cfg = { manager_config meshes, quadrics, textures, attributes; texture_policy; work_budget }
sv::mesh_manager::create(ctx, cfg)     // cfg = manager_config { resource_budget budget }; ctx must outlive it

// What you hand a manager: an owning cc::pinned_data payload + the cc::hash128 that identifies it.
sv::triangle_data          // { pinned_data<pos3f const> positions; hash128 hash; } — non-indexed list, 3 positions per triangle
sv::indexed_triangle_data  // { pinned_data<pos3f const> positions; pinned_data<u32 const> indices; hash128 hash; } — 3 indices per triangle
T::create(range…)          // pins (moving an owning rvalue in, deep-copying a borrow) + hashes now (XXH3-128); call once at authoring time, not per frame
sv::hash_bytes_of(span) / sv::combine_hashes(a, b)  // the hashing primitives, if you key content yourself

mesh_manager::acquire(triangle_data) -> mesh_id          // O(1) if resident; else streams into the pools with indices 0, 1, 2, ..., and builds nothing — needs no ray tracing
mesh_manager::acquire(indexed_triangle_data) -> mesh_id  // same, with the caller's indices: a BLAS built later follows their primitive order
mesh_manager::acquire_blas(cmd, id) -> blas_handle const& // built onto cmd from the mesh's range of the pools the first time, held after; id complete, ray tracing required
quadric_manager::acquire_blas(cmd, id)                    // the same, a procedural BLAS over the batch's boxes
mesh_manager::vertex_pool() / index_pool()                // -> sg::buffer<pos3f> / <u32> const& — EVERY mesh's geometry; replaced when it grows, so read it per frame
mesh_manager::vertex_pool_capacity() / index_pool_capacity() // -> isize — grows by doubling, never shrinks
sv::geometry_range       // { isize base_vertex, vertex_count, first_index, triangle_count; index_count() } — indices relative to base_vertex
sv::mesh_record          // { residency state; geometry_range geometry; blas_handle blas (null until a trace);
                         //   f32 surface_area (object space, summed at acquire); buffer<f32> emitter_cdf (null until an emissive instance is traced); }
mesh_manager::acquire_emitter_cdf(cmd, id) -> buffer<f32> const*  // the two-level area CDF, built on the GPU onto cmd once and held; null while its kernels compile
mesh_manager::acquire_world_area(cmd, id, linear) -> optional<f32> // id's exact world area under a non-similarity placement, summed on the GPU; none until it lands
sv::emitter_cdf_block_size / sv::emitter_cdf_block_count(n)   // 256 triangles a block; the CDF holds n + blocks + 1 floats (shaders/emitter_cdf.sgl)
manager.get(id) / get_ptr(id) / contains(id)        // resolve an id back to its record (get_ptr also LRU-touches)
manager.set_limits(max_bytes, max_idle_epochs)      // change the budget at runtime (0/‑1 = unbounded/never)
manager.used_bytes() / count() / evict(id)          // current residency; manual drop
resources.advance_to(epoch)                         // reclaim + advance; IDEMPOTENT, so every window's draw path may call it and the first one pays
resources.current_epoch()                           // -> sg::epoch — what it last advanced to
sv::mesh_id / instance_id / attribute_id / tlas_id / texture_id / buffer_id   // enum class : u32; ::invalid == u32(-1) (ids mint from 0)
```

The managers ride on `sv::impl::lru_pool<Id, Record>`, the reusable id-pool.
It mints ids, tracks each record's byte size and last-used epoch, and evicts on the idle timeout or the byte budget, least-recently-used first.
It never evicts this frame's working set; `advance_to` in its header states that rule exactly.
It is content-addressed: records go in under the caller-supplied `cc::hash128`, so `acquire` is O(1) and never re-uploads content it already holds.
The mesh and texture managers never hash anything themselves, so hash load stays where the caller schedules it and never lands inside a per-frame acquire.
The drawing manager does: `acquire(set)` hashes the set, and `scene_ref::add_annotation` builds and hashes its box every frame.

#### Bindless tables — declared by module `tracer`, owned by the manager

```cpp
sv::bindless_table          // enum class : u8 — textures_1d / _1d_array / _2d / _2d_array / cube / cube_array / _3d / buffers (+ count_)
sv::bindless_bindings()     // -> span<sg::binding const> — `binding bindless` of shaders/sgl/tracer_bindings.sgl, in table order: THE layout
sv::name_of(table)          // -> cc::string_view — the shader-visible binding name: bindless.textures_2d, bindless.buffers, … — what a footprint resolves by
sv::texture_array_of(table) / sv::buffer_array()  // -> sg::texture_array_binding / sg::buffer_array_binding — the module's generated handles, which declare_array_*_access takes
sv::capacity_of(table)      // -> u32 — the module's element count for it; a size is changed in the .sgl, not in a config
sv::bindless_group          // -> int — 1: the slot the tables bind at in the tracer's pipeline layout

m.acquire_texture(table, raw_view) -> sg::bindless_index   // THIS EPOCH ONLY; asserts when frozen
m.acquire_buffer(raw_view) -> sg::bindless_index           // the same for the byte-address table
m.pin_texture(table, raw_view) -> sg::bindless_element_handle  // pinned; h->index() outlives the epoch. NOTHING in sv uses one
m.pin_buffer(raw_view) -> sg::bindless_element_handle          // the same for the byte-address table
                                            //   a pin needs no unlock, and is recorded for the access declaration like an acquire
m.lock() / unlock() / is_locked()           // refuse acquires while a snapshot is bound — the manual pair
m.freeze() -> sv::bound_resources           // RAII: locks, snapshots, unlocks when it dies. SEVERAL per epoch are fine
m.try_freeze() -> result<bound_resources>   // the same, failing unlocked where freeze throws (a heap that cannot hold the snapshot); a trace declines on it
                                            //   a DIRTY snapshot is a whole-table copy in the persistent heap: acquire for every recording first, then freeze
                                            //   — viewer_renderer runs view_renderer::acquire_trace for each trace before the first, so a frame mints one
bound.group() / bound.layout()              // -> the group to bind, and the layout a pipeline composes it as one of its groups
bound.elements(table)                       // -> span<u32 const> — this epoch's acquired indices, for declare_array_*_access (an undeclared array the code indexes LOGS and is barriered whole)
auto const d = bound.declare_raytracing_access(cmd)  // -> sv::declared_tables — EVERY table, empty ones included, for every trace while `d` lives
bound.declare_compute_access(cmd) / bound.declare_raster_access(cmd)  // the same for every dispatch / every draw of the open scope
                                            //   declare once per routine, not per op: a later op binding group() skips the element work
                                            //   GOTCHA: must die before the submit, and must meet group() bound at some op, or it asserts
m.bindless_layout()                         // -> the same layout, without taking a snapshot
m.table_capacity(table)                     // -> u32 — capacity_of(table), as the array holds it

// textures + the follow-up work their policy asks for
sv::texture_data::create(pixels, format, w, h, mip_count=1)  // pins + hashes; the SHAPE is part of the key, not just the bytes
sv::adoptable_texture(ctx, format, w, h) -> texture_2d_description  // full chain + the usage the manager's mips and encode need
sv::texture_data::adopt(texture_2d, key, written_mips=1, summary={})  // a texture already on the GPU, no pixels; `key` is the caller's content hash
m.acquire_texture(texture_data) -> sv::texture_id   // O(1) if resident; else creates the FULL chain, uploads what was supplied, queues the rest
m.textures.get_ptr(id) -> texture_record const*     // { texture_2d texture; residency state; i32 uploaded_mips, total_mips; optional<value_summary> summary; }
sv::value_summary                                   // { vec4f mean, min, max; bool exact; } — per channel, read on the CPU at acquire; min/max bound every value only where exact
sv::summarize_texels(bytes, format, w, h) / summarize_elements(bytes, format, n) // -> optional<value_summary>; BC decoded by babel::bcn and never exact; past 65536 texels or elements, read in runs and never exact
m.record_pending_work(cmd) -> i32   // collects whatever transfers landed, then records follow-up work; returns dispatches spent
m.wait_for_pending_uploads()       // blocks until every transfer lands, then finishes them — for a caller with no frame loop
m.settling_count()                 // -> isize, payloads still in flight across the managers
sv::residency                      // pending | base_resident | complete | failed — on EVERY record, not just textures
m.meshes.placeholder_blas()        // -> the shared unit cube every pending mesh is traced as; ray tracing required
m.meshes.placeholder_geometry()    // -> geometry_range const& — the cube's range of the pools, which a pending mesh's instance record names instead of its own; no ray tracing needed
m.context()                        // -> sg::context& every manager records into
m.pending_work_count()              // -> isize — resources still waiting for their follow-up
// config: { texture_policy textures_policy = {.generate_mips = true, .compress = true, .compress_min_extent = 64}; work_budget work = {.max_dispatches_per_epoch = 16} }
// compress: a complete RGBA8 texture (mips generated first) is re-encoded to BC7 behind the SAME texture_id, at a quarter
//   of its memory; queued as follow-up work like the mips, needs sg::feature::texture_compression_bc, and frees the RGBA8 one
// payload transfers are NOT budgeted here — they ride ctx.stream, paced by its copy actor and ordered by priority
```

**The two budgets are different things.** Bytes in flight are sg's to schedule (`ctx.stream.set_upload_ratio`, per-handle priorities, aging).
What `work_budget` bounds is the work that runs *after* a resource lands — mip generation and BC7 compression — and leaving it unbounded is what produces the microstutter.
A chain is never split across epochs: a partially generated one would read as complete while its tail is uninitialized.

The layout is hand-written rather than reflected, so the manager is constructible before any shader compiles — a shader matches the names above.
The lock lives here rather than on `sg::bindless_array` because the invariant spans every array over one staging group.
What keeps an index valid is sg's reclaim rule, not the lock: a full array reclaims only what was NOT acquired this epoch, and never a pinned element.
See the header's TODO block for what that leaves open.
An index that must outlive its epoch is *pinned*, and the type system enforces it: a `bindless_index` cannot be stored where a persistent one belongs.
**sv pins nothing.** Every index a hit reads is acquired for the epoch that records with it, which is what makes `bound.declare_raytracing_access` complete by construction rather than by remembering.

## Rendering

The view renderer, its plan, and driving it by hand.

### Rendering — the view_renderer + routines

```cpp
// Both the FRAME's job — once, before the first view resolves its ids or reaches for its accumulator.
resources.advance_to(ctx.current_epoch())
store.begin_frame(u64(ctx.current_epoch()))               // reclaims idle view textures; skipping it only means nothing is reclaimed

// One view -> the texture the store keeps under its id. A convenience for a caller tracing a single view with no plan.
sv::view_renderer::execute(cmd, view_data, resources, store) -> sg::texture_2d
                                                          //   traces into a PERSISTENT rgba16f target keyed by v.id, sized from v.resolution
                                                          //   blends in place, restarting whenever the traced image changed at all
                                                          //   the store owns it: holding it past the next execute/begin_frame for that id is invalid
                                                          //   assumes ONE traced layer per view; the plan path below is per (view, layer)
store.accumulated_frames(view_id) -> u32                  // frames accumulated so far; 0 after a restart. For tests and debug overlays
store.min_accumulated_samples(id) / .is_accumulation_converged(id, samples = {})
                                                         // samples per pixel folded over EVERY traced layer — what convergence actually means

// The whole frame, from its plan: every trace first, then one pass per refreshing target, the output last.
sv::viewer_renderer::execute(cmd, def, plan, resources, store, output)   // output = a sg::color_target, e.g. rt.cleared(clear_color)
                                                          //   `store` MUST be the one `plan`'s view_history was read from
                                                          //   nothing writes the gaps a layout leaves — pass output.cleared(...)
                                                          //   an empty plan still opens no pass; an empty def leaves the clear alone to land

// The leaf routines they drive — each an sg::render_routine<> (everything that traces/draws is a routine):
sv::pathtrace_routine::execute(cmd, pt_trace_desc)   // builds the TLAS + dispatches shaders/tracer_pipeline.sgl into the image target; declines until its hit groups, description and pipeline land
sv::pathtrace_routine::is_ready(cmd)                 // -> whether the LAST execute dispatched; false before the first one
sv::pt_trace_desc                                    // the trace's targets and constants, plus:
                                                     //   instance_table — one instance record per TLAS instance, in that order
                                                     //   hit_groups     — the permutations; tlas_instance::hit_group_offset is 2 * index, rewritten to that permutation's row
                                                     //                    one not compiled yet is substituted by fallback / quadric_fallback, by its kind
                                                     //   lights         — every light, grouped by path (pt_light_table::records); NULL means none, and light_count must be 0
                                                     //   emitters       — one emitter_record per record of path sv::light_path_mesh, in their order; NULL means none
                                                     //   bindless       — &resources.freeze()'s value, bound as the pipeline's second group
                                                     //   frame, background and lights need sg::buffer_usage::readonly_buffer (read as storage)
                                                     //   the guide and split targets are typed: rgba16_float / r32_float / r16_float / rg32_float as sv allocates them
sv::emitter_record_of(instance, cdf, triangles, blocks, emission) // -> emitter_record: the CDF, and where each emission factor lives, which tracer.emitter_radiance reads
sv::impl::emitter_estimate_of(emission, block, sources)          // -> optional<emitter_estimate>: selection's mean radiance, `unseen` where it rests on a stand-in for black; empty, so camera-only, where the emission is proven dark or not finite (rendering/impl/emitters.hh)
sv::raster_routine::execute(cmd, raster_frame_desc)  // one draw per raster_draw through its permutation's raster pixel stage, into a raster_gbuffer; declines while the vertex stage builds
sv::raster_frame_desc                                // { raster frame constants; background, instance_table, lights, decals; draws; permutations; fallback; bindless; targets }
sv::raster_draw                                      // { u32 instance, triangle_count, permutation, first_index, base_vertex } — indexed through raster_frame_desc::index_pool, no vertex buffer
sv::raster_gbuffer                                   // { color rgba32f; normal, albedo, specular_albedo rgba16f; depth r32f; roughness r16f; motion rg32f; primary_depth r32f }
                                                     //   the layer's slots, every one render_target-capable; THE seam a hybrid lighting pass reads
sv::default_frame_constants()                        // -> shaders::tracer::frame_constants: 16 spp, 5 bounces, rng_seed 1, all else 0 — the generated 256-byte block
sv::pt_light_table::grouped(span<light_record>, sel) // -> { records grouped by path, path_offset[5], path_count[5] } — a counting sort; each run keeps the given order
                                                   //   path sv::light_path_mesh (4) is an emissive instance's record, last; describe_in writes its offset as emitter_offset
                                                   //   sel = light_selection::power (default): half by power, half uniform over lit lights, into select_pdf/select_cdf; ::uniform writes 0s
table.describe_in(fc)                                // writes light_count, the per-path table and emitter_offset into the frame block, so they cannot disagree

sv::shader_package()                                 // the one SGL package: tracer + module tracer, layout and depth fill; sv's default library adds it
```

[`pathtrace_routine.hh`](src/shaped-viewer/rendering/pathtrace_routine.hh) describes the integrator: next-event estimation toward one light, and the SH environment.
The light is picked half by power and half uniformly.
Each is balance-heuristic weighted against the BSDF-sampled bounce ray, so a near-smooth surface under a small light converges instead of sparkling.
That is why it converges at far fewer `samples_per_pixel` than a naive path tracer.
The environment's light is a control variate under `environment_estimate::exact`, its integral added and what the environment sample and the bounce would carry of it unshadowed subtracted.
Its diffuse half is the SH irradiance through the diffuse lobe; its specular half is the closure's own lobe, integrated over the SH sky from two draws that trace no ray.
Where nothing blocks the sky the samples cancel, and a shadow keeps what its blocked rays subtract.
`sample_environment` in `tracer_shade.sgl` forms it, and its caller adds `environment_specular_variate` beside it, which nests too deep to inline inside.
Where most of the sky is blocked, as inside a room seen through its window, it is noisier than the sampled estimate: issue `feat-sv-environment-variate-indoors`.
What a caller supplies is a view.
The `view_renderer` groups the layer's lights into a `pt_light_table`, uploads it as `traced.lights`, and writes its table into the frame constants.
Every path is traced; a point or a parallel light is a delta and has next-event estimation alone (docs/lights.md).
The pick probability (`light_record::select_pdf`) is inside the light's density, so the next-event sample and the bounce ray reaching a light stay balanced however the lights are picked.
A layer with no lights falls back to `layer::fallback_light` — `sv::default_fallback_light()`, a sun — which `scene.fallback_light(cc::nullopt)` turns off.

**Denoising.** A layer with `render_settings::reconstruct` on is denoised right after its trace, and its parent samples the result.
- **Temporal while the mean is young, spatial after.** For `render_settings::temporal_denoise_frames` (16) frames after a restart, a temporal
  member (SVGF under `automatic`) denoises this frame's own samples; then à-trous takes over on the mean, backing off with its sample count.
  A named spatial member (`atrous`) never takes the temporal branch.
- **The hand-off is crossfaded**, over `render_settings::temporal_denoise_fade_frames` (8) accumulated frames: both members run and
  `sr::mix_routine` blends one into the other, because the two make visibly different images of the same estimate.
  The fade adds a `temporal_id::denoised_crossfade` slot; 0 hands over in one frame.
- **`view_ref::camera_cut()`** says the camera jumped rather than moved, or the scene was replaced by another.
  The temporal history and the motion guide's previous camera are dropped, so nothing reprojects across a cut.
  It is sticky until a frame traces the view, and it restarts no accumulation of its own.
- **The specular guides** `temporal_id::specular_albedo_guide` (F0, blended to the base colour by metalness) and `roughness_guide` (the coat's where a coat covers the base).
  Declared for every member with the other guides: a split member reads them beside the diffuse albedo, and à-trous and SVGF demodulate by the sum of the two, since a metal's diffuse albedo is zero.
  Module `openpbr`'s guides (shaders/sgl/openpbr_guides.sgl) hold all three functions apart from the tracer's bindings, which is what lets `tests/shaders/bsdf_probe.sgl` assert on them.
- **Slots per such layer**: `temporal_id::normal_guide`, `depth_guide`, `albedo_guide` (diffuse) and `denoised`, declared by `temporal_inputs_of`.
  A layer that may denoise temporally adds `frame_samples` and `motion_guide`; the first holds the temporal member's own history, the second the last camera.
  The tracer writes those two only on the frames the temporal member runs, so a still view past the hand-off pays for neither.
- **A split-signal member adds three more**: `temporal_id::frame_diffuse`, `frame_specular` and `hit_distance_guide`, all three or none.
  The two radiance halves sum to `frame_samples` exactly, so a member reading them sees the same frame the others do rather than a second trace.
  Declared like the specular pair, but WRITTEN only when the member that actually resolves on this device reads them, and only on the frames it runs.
- **`sv::matrices_of(camera_record, near_plane)`** turns the raygen's pinhole basis into the `world_to_view` / `view_to_clip` pair `sr::reconstruct_guides` asks for.
  They exist for a denoiser or an upscaler that reprojects in world space, whether the layer was traced or rasterized.
  `right_scaled` and `up_scaled` carry `tan(fov / 2)` in their lengths, which is the projection's diagonal.
  `reconstruct_guides::jitter` stays zero at full size for a traced layer: the raygen offsets every primary ray randomly WITHIN its pixel, so the samples' mean is the centre.
  A full-size hybrid frame shifts its whole raster by one Halton (2, 3) offset per sample of the mean, and declares it, since a raster samples only where the projection puts the centers.
  The per-frame offset a temporal upscaler reconstructs from is the other kind: a frame traced at the upscaler's extent takes one, and passes it as `.jitter` beside `.previous_jitter`.
- **Samples restart automatically, the temporal history only by hand** — `view.camera_cut()`, or `view.restart_accumulation()`, which restarts both.
  Motion, deformation, meshes and lights coming and going and material edits all restart the mean and leave the history to follow them per pixel.
- **The motion guide follows the camera, and a deforming frame mesh that says where it was** (`triangle_geometry::with_previous_positions`).
  The hybrid, raster and wavefront write it; the megakernel's is the camera's alone, and so is a moved transform's in every one of them.
  A caller that replaces the scene outright calls `camera_cut`, which is the only way the viewer learns of it; the denoiser itself rebuilds only on a new extent or member.
  A capture's drained loads cut the history on the run's first frame only (`capture_session::drain_cuts_history`); later frames restart the means alone.
  `sr::reconstruct_history::restarts()` counts the calls that started cold, which is how a test sees a history survive.
  The raygen blends the guides beside the mean on a count of their own, so turning denoising on mid-estimate restarts nothing.
- **A denoiser still compiling declines the frame**, so a capture never saves the raw mean where a denoised image was asked for.
  One that cannot run presents the raw mean and logs once.
- **Only the plan path denoises.** `view_renderer::execute`, the single-view entry point, still returns the raw accumulator.

**Raster layers** (`render_settings::mode = render_mode::raster`, [docs/raster.md](docs/raster.md)) go through the same plan trace, and draw instead.
- **Every frame is final**: the accumulation slot holds `accumulation_sample_cap` samples the frame it lands, so `is_accumulation_converged` and a capture finish at once.
  A frame drawn through a stand-in for a material still compiling is not final, and restarts next frame.
  One for a material that failed for good is final: the routine reports what it bound as a `stand_in_report`, whose hash the image's folds in.
- **The G-buffer is written every frame, denoised or not**, into the guide slots of the same meaning.
  Those are `normal_guide`, `depth_guide`, `albedo_guide`, `specular_albedo_guide`, `roughness_guide` and `motion_guide`.
  `reconstruct` is ignored, and nothing denoises.
- **A landed quadric batch is skipped**, with one warning per layer; triangle meshes, cutouts, decals and drawings work.
  One still streaming draws as its placeholder box, as a pending mesh does.
- **No ray tracing needed**: a raster layer builds no acceleration structure and never waits on the tracer.
  It does need `binding_arrays`, which `tracer.bindless` requires, so it draws on dx12, vulkan and metal and not on webgpu.
  A traced layer on a device without `raytracing_pipeline` is declined, with one logged error; `viewer::try_create` no longer refuses such a device.

The view's `background` (RGB SH) is packed to `background_gpu` and bound at b1.
The flat and path-tracer misses both reconstruct from it the environment radiance an escaped ray sees; the shadow miss carries visibility only.

**Temporal accumulation** rides on that persistent target: `accum_frame == 0` overwrites, anything above blends into it in place at a weight of `1 / (accum_frame + 1)`.
It stops at `sv::accumulation_sample_cap` (16384 samples per pixel), which bounds GPU LOAD rather than the estimate.
**Convergence counts samples per pixel, never frames**: a megakernel frame holds `samples_per_pixel`, a wavefront frame whatever its rounds finish.
A wavefront layer's count is the fewest any pixel holds, read back from the GPU a frame or more late.
The target is `rgba32_float` and the mean stays exact, so what the cap costs is only a mean nobody is still looking at.
Restarting is therefore the whole policy, and the signal is a hash of the bytes the trace uploads — camera, size, lights, background, settings, every instance transform, geometry identity.
Hashing what is uploaded rather than what the view holds is what keeps it from drifting away from the shader.
The camera is in it deliberately: every sample the target holds was drawn through one eye, which is what makes the mean the image this frame is asking for.
`view::position` is deliberately outside it: it only decides where `viewer_renderer` blits, so relayout must not discard a converged image.

### Render plan — a frame flattened into recording order

`build_render_plan` is a **pure function** holding no GPU resources, so every invariant below is testable headless ([tests/render-plan-test.cc](tests/render-plan-test.cc)).

```cpp
sv::build_render_plan(def, output_size, frame_index, history) -> render_plan
sv::render_plan                  // { vector<plan_target> targets; vector<plan_trace> traces; vector<layout_draw> draws;
                                 //   vector<hit_region> hit_regions; vector<plan_diagnostic> diagnostics; vector<view_id> reachable; }
plan.draws_of(target)            // -> span<layout_draw const>; that target's whole pass, in draw order
plan.validate()                  // -> bool; every draw's source target index is BELOW the target it writes
sv::plan_target                  // { view_id id; view_index view; vec2i resolution; pixel_format; bool is_output; bool refresh; } — dependency order, output last
sv::plan_trace                   // { view_id id; view_index view; u8 layer; vec2i resolution; } — one per scene_3d layer
sv::layout_draw                  // { draw_kind kind; aabb2i dst_rect; vec4f color; draw_source primary, secondary; sampler_mode; layer_blend; float opacity; post_process; layout_node_id node; }
sv::draw_kind                    // background | border | view | wipe
                                 //   background and border are both flat-color fills through one pipeline; the plan keeps them apart so it reads as a description
sv::draw_source                  // { draw_source_kind kind; u32 index; aabb2f uv; } — target | trace; uv is where fit + zoom already resolved to
sv::hit_region                   // { view_index view; view_id id; layout_node_id node; aabb2i window_rect; vec2f scale, offset; u32 parent; u32 order; }
                                 //   `parent` is an index into hit_regions, NOT a node — one region per reference, so two can share a node
sv::pick_hit_region(regions, pt) // -> u32 into hit_regions; painter's order via the parent links, sv::invalid_hit_region when nothing is hit
sv::view_history                 // { map<view_id, view_history_entry> entries; } — what the renderer already holds, so refresh is decided purely
sv::max_layout_depth / sv::max_plan_targets   // guards; exceeding them reports a diagnostic rather than asserting
```

Three properties worth knowing:

- **Traces hoist above every pass.** No trace reads a target in the same frame, so a three-level nest still costs exactly one dispatch to raster alternation, whatever the depth.
- **A shared view renders once.** Two leaves naming the same view get one target, sized by the *largest* rect that asks for it — not the first, which would make the image depend on sibling order.
- **A cycle degrades.** It reports a `plan_diagnostic` and drops that one leaf; every sibling still renders.
  A view tree is frequently data, so it must not assert.

### Driving the renderer by hand

`sv::interactive` does all of this for you; this is the path for embedding sv in a loop you already own.

```cpp
// setup (once): build the scene through the managers
auto resources = sv::gpu_resource_manager::create(ctx, {.meshes = {.budget = {.max_bytes = 256 << 20}}});
auto const item = resources.acquire_scene_item(mesh);   // geometry, the material resolved, its permutation generated

// per frame: describe -> flatten -> record -> present, in one command list
auto def = sv::viewer_definition{};

auto v = sv::view_data{};
v.id = sv::view_id::from_string("main");
sv::ensure_scene_3d(v).items.push_back(item);
def.views.push_back(cc::move(v));

// a root view whose one layer is a layout naming that view — what sv::viewer synthesizes per frame
auto const root_node = def.nodes.add_container(sv::invalid_node);
auto leaf = sv::layout_leaf{};
leaf.views.push_back(0);
def.nodes.add_leaf(root_node, cc::move(leaf));

auto root = sv::view_data{};
root.id = sv::view_id::from_string("root");
root.layers.push_back({.kind = sv::layer_kind::layout, .blend = sv::layer_blend::replace, .root_node = root_node});
def.root_view = sv::view_index(def.views.size());
def.views.push_back(cc::move(root));

auto const plan = sv::build_render_plan(def, {w, h}, frame_index, history);

auto rt = sc->acquire_backbuffer();
auto cmd = ctx.create_command_list();
resources.advance_to(ctx.current_epoch());                 // both once per frame, before anything reaches for a texture
store.begin_frame(u64(ctx.current_epoch()));
sv::viewer_renderer::execute(*cmd, def, plan, resources, store, rt.cleared(clear_color));
ctx.submit_command_list_and_present(*sc, cc::move(cmd));

// a GUI over the frame is a SECOND pass — every trace must precede any pass, so the frame's cannot be shared
auto const frame = sr::imgui_routine::prepare(*cmd, ImGui::GetDrawData()); // before the scope: imgui's copies
auto scope = cmd->raster.render_to({.color_targets = {rt.preserved()}});   // preserved() keeps the frame underneath
sr::imgui_routine::execute(scope, frame);
```

### Rendering internals

```cpp
sv::view_renderer::resolve(cmd, plan, store) -> plan_resources    // allocates/resizes every texture the plan names, and TOUCHES EVERY REACHABLE VIEW
                                                           //   even a throttled one, or the idle reclaim frees a texture its parent is about to sample
                                                           //   plan.temporals is what it allocates from; a trace's output is looked up by temporal id
sv::plan_temporal                // { view_id id; u64 temporal_id; vec2i resolution; pixel_format format; u64 reset_hash; } — a temporal_input, sized
sv::view_renderer::trace(cmd, def, plan, i, res, resources, store)  // one dispatch, with no rendering scope open
sv::plan_resources               // { vector<texture_2d> targets, traces; } — .textures() -> plan_textures spans; the output's slot is empty (it is the caller's)
sv::viewer_renderer::execute(cmd, def, plan, resources, store, output)   // traces first, then one layout_routine pass per refreshing target
sv::layout_routine::execute(scope, window_id, draws, textures)    // borders + placed views + wipes; the ONLY thing that writes a target
```

`sr::blit_routine` is no longer used by sv: the layout routine owns compositing end to end, so blending, fitting and sampling live in one place.

## The Viewer

The ready-made viewer, its camera control and input.

### Viewer + authoring API

`sv::interactive` opens a viewer and hands back its frame loop, which **owns** it — so nothing needs a variable for the viewer and nothing needs tearing down.
No context is threaded through: one is acquired through the provider `sv::set_acquire_context` installs, or from a built-in default.

A frame carries the whole *window* surface, which carries the whole *view* surface, so the shorthand and the long form are the same call:
`f.add_scene()` is exactly `f.window().view().add_scene()`.

```cpp
sv::set_acquire_context(p)       // p = sv::context_provider = cc::unique_function<cc::result<sg::context_handle>()>; unset by default
                                 //   sv::set_acquire_context([] { return sg::create_dx12_context({.adapter = sg::backend::dx12::dx12_adapter::warp}); }); pass {} to clear
                                 //   called AT MOST ONCE per process: the handle it returns is what every viewer gets, so it needs no static of its own
sv::acquire_viewer_context()     // -> cc::result<sg::context_handle>; the provider, or the default, memoized
                                 //   the default is dx12 on Windows, metal on Apple, webgpu on the web, where only the async form reaches it
sv::acquire_viewer_context_async()  // -> cc::shared_async<cc::result<sg::context_handle>>; the same, awaited: on the web the page's WebGPU device

sv::interactive("id", cfg)       // -> frame_range owning its viewer; cfg = viewer_config { title, width, height, buffer_count, headless, surface }
                                 //   title is optional: unset takes the id, up to its ## — so naming a viewer usually titles it too
                                 //   headless: no window system, no window, no swapchain, nothing presented — composites into an offscreen texture
                                 //   surface: an sg::swapchain_description to present into without a window system — the page's canvas on the web;
                                 //     its client_size or headless_extent is the first size, nothing polls input, request_close ends the loop
                                 //     viewer.set_surface_size(size) asks a canvas for a new size from the next frame on
                                 //   SC_CAPTURE turns this on by itself and installs a capture, but only for an example its .capture.json declares
sv::interactive(ctx, "id", cfg)  // the same on a context the caller owns and keeps alive
sv::interactive([ctx,] "id", cfg, req)  // takes this sr::capture_request instead of the environment; req must be active with an output path
                                 //   how a test reaches req.clock_seconds, so a capture timeout is advanced rather than waited out
sv::interactive_async([ctx,] "id", cfg)  // -> sv::async_frames owning its viewer: THE LOOP THAT RUNS IN A BROWSER, natively the same loop
                                 //   auto frames = sv::interactive_async("id");  while (auto* f = co_await frames.next()) { ... }  // in an ASYNC_EXAMPLE
                                 //   in a page: draws into #canvas, takes its input, follows its size, paces to the browser's frames,
                                 //     clears the shell's loading overlay; under node: headless, 300 frames, as a smoke run
                                 //   the frame is good until the next next(); a loop left by break finishes its viewer in the background
                                 //     on a context that never blocks (sv::background_work covers it), in the destructor elsewhere
sv::interactive_async(ctx, "id", cfg, req)  // the same, taking this capture: what an ASYNC_TEST captures in, since interactive's
                                 //   loop blocks the worker it runs on and starves the builds its frames wait for
                                 //   a frame a routine declined paces on ctx.routines.progress(), so the loop gives its thread up
sv::render_settled([ctx,] "id", {.size, .samples, .timeout_seconds}, [&](sv::frame& f) { ... })
                                 // -> cc::result<sv::settled_image>: the loop inside one call, the capture handed back as rgba bytes
                                 //   the same body draws the same image here and in a window; .settled is false where time ran out
                                 //   .channels: what the first wavefront layer averaged at its primary hits, render_settings::channels =
                                 //   u32(sv::render_channel::position) | ... (position+coverage, view_depth, normals, base_color, material, instance, radiance)
                                 //   radiance: linear, premultiplied by its coverage in .w, no backdrop in it — the layer to composite over another image
sv::viewer::try_create("id", cfg) / ::create("id", cfg)        // the viewer by hand; also the (ctx, ...) overloads
viewer.frames() -> frame_range;  viewer.request_close()
                                 //   yields sv::frame_scope: a frame whose destructor presents, so the loop body needs no present call
                                 //   leaving the loop (window closed, or a `break`) closes the window — the range owns the loop's life

// the manual loop, for an application whose own loop must stay in charge — same frame, same authoring calls
viewer.is_running()             // -> bool; not close-requested, not quit, not device-lost
auto& f = viewer.begin_frame()  // -> frame&, owned by the viewer; `!f.is_open()` means it cannot draw right now, so `continue`
viewer.end_frame()              // presents it — a bare frame ends nothing itself, so every open one needs this; blocks on the frames in flight

// the same loop on a context that never blocks (WebGPU): awaited, never waited for
co_await viewer.end_frame_async()  // presents and hands back the frames-in-flight wait; awaiting it returns a page's thread to the browser
co_await viewer.finish()           // drains what the destructor would; REQUIRED there, since a never-block destructor cannot wait

// on a frame — plus everything a window and a view offer, inherited
frame.window() / frame.window("name")  -> window_ref           // the default window, created on first use
frame.view()                           -> view_ref             // == window().view(): the root view the window presents
frame.viewport_size() -> vec2i;  frame.id() -> u64
frame.seconds() / frame.delta_seconds() -> double              // since the loop started / since the previous drawn frame (0 on the first)
                                                               //   a capture's clock instead: SC_CAPTURE_TIME + i / SC_CAPTURE_FPS on sequence frame i, held while it converges
                                                               //   both sampled once per frame, so every view animates off the same instant
auto id = frame.scoped_id(i);  frame.id_seed()                 // RAII id scope, so one name in a loop names N views
frame.push_id(i) / frame.pop_id()                              // the same, explicit — every push needs its pop
frame.present()                                                // flatten + record + present; idempotent
                                                               //   a frame_scope's destructor is this call, and viewer::end_frame is too
frame.pending_resource_work() -> isize                         // resources still owing post-load work (mip generation and its kin)
frame.input_events() -> cc::span<sr::input_event const>        // this frame's input, the controllers' included; a file drop is is_file_drop()
frame.background_work() -> cc::shared_async<cc::unit>          // settles once the background work so far is done, including process-wide compiles and cache writes; what it covers is internal
                                                               //   0 does NOT mean settled, and it never restarts accumulation: that work
                                                               //   changes a texture's contents, not its id, so accumulated_samples cannot see it
view.accumulated_samples() -> u32                               // the SLOWEST traced layer's samples per pixel; 0 for a view with none
view.restart_accumulation()                                     // every traced layer starts over, its denoiser's history too: a reset button, or a change the hash cannot see
                                                               //   never layer 0 by fiat: a layout or ui layer below the scene puts the trace at 1
                                                               //   a wavefront layer's reads back from the GPU, so it trails the image by a frame or more
view.is_accumulation_converged(samples = {}) -> bool            // ASK THIS, not the counter: a layer stops at sv::accumulation_sample_cap (16384),
                                                               //   so a target above the cap is one `accumulated_samples()` can never reach
                                                               //   unset samples = "finished as far as it can"; false for a view with no traced layer
frame.register_capture("name", body)                           // a named capture; body runs INLINE here, every frame, only when it is the one taken
frame.hold_capture("why")                                      // this frame is not the finished image (a load of your own); holds THIS frame only
                                                               //   takes sv::capture_context { first_frame, name, size }
                                                               //   MUST be idempotent after the first frame, or accumulation never settles
                                                               //   the name must also appear in the example's .capture.json; a mismatch fails, never falls back

// on a view — the layout layer is created lazily, so you only pay for what you name
view.add_scene()                 -> scene_ref                  // APPENDS a 3D layer; a traced layer is forced to `replace`, so a second one overwrites the first
view.layout_rows(style) / .layout_columns(style) / .layout_grid(c, r, style) / .layout_grid(params, style) / .layout_auto_grid(style, params) -> layout_ref
                                                               //   fills the view with a tree; asking twice returns the SAME tree
                                                               //   all one container: rows pins one column, columns one row, the params form pins either
view.camera(cam)                                               // the caller owns it THIS frame: the controller leaves this view alone
view.initial_camera(cam) / .initial_orbit(orbit) / .initial_fps(pose)
                                                               //   applied only the first time this id is seen
view.reset_orbit(orbit)                                        // jumps the orbit controller there NOW; the user keeps orbiting from it
view.camera_style(sv::camera_style::fly)                       // which built-in controller drives this view; orbit by default
                                                               //   RE-ASSERT every frame — dropping it hands the view back to orbit
                                                               //   the camera survives the switch: the incoming controller is re-seeded from it
view.resolution(vec2i)                                         // pin a fixed pixel size instead of taking the rect it lands in
view.refresh_rate(rate)                                        // 1 every frame, 0.5 every second frame
view.display_name("name") / .display_name() -> string_view     // persistent; defaults to the id up to its ##, and "" restores that default
view.id() -> view_id

// on a layout — the handle IS the container, so nothing has to be closed and there is no "current" one
layout.add_view("id")            -> view_ref                   // a leaf holding one view; the common case
layout.leaf()                    -> leaf_ref                   // an empty leaf, for several views or a post-process
layout.rows(style) / .columns(style) / .grid(c, r, style) / .grid(params, style) / .auto_grid(style, params) -> layout_ref
layout.relative(placement, style)-> layout_ref                 // out of flow, drawn in front — an inset or an overlay
layout.style(box_style)

// on a leaf / a scene
leaf.add_view("id") -> view_ref;  leaf.post_process(p);  leaf.fit(m);  leaf.sampler(m);  leaf.allow_zoom(b);  leaf.title(false)
// every leaf shows its view's display_name in a 22-logical-px strip above it unless title(false); the strip is cut from its rect
scene.add_mesh(sv::mesh)    -> mesh_ref                   // geometry, attributes and textures upload here, keyed by the mesh's own hashes
scene.add_mesh(sv::resident_mesh)         -> mesh_ref                   // already resources: nothing to look up
scene.add_mesh(sv::mesh, sv::mesh_lifetime::frame) -> mesh_ref          // geometry uploaded inline for this frame alone: never streams, never a placeholder
scene.add_light("id", sv::light) -> light_ref               // the id is hashed under the id stack, like a view's; one id twice in a layer ASSERTS
scene.add_point_light / add_spot_light / add_rect_light / add_directional_light / add_sun_light("id", ...) -> light_ref
scene.fallback_light(optional<light>)                        // traced when the layer has none; a sun by default, nullopt for none
scene.background(bg) / .settings(render_settings)
scene.settings({.samples_per_pixel = 4, .reconstruct = {.denoiser = sr::denoise_method::automatic}})  // a denoised layer
mesh_ref.visible_to_camera(false)                            // quadric_ref's too: hidden from the camera's own rays alone, still casting shadows and bouncing light
mesh_ref.transform(t);  light_ref.light(l);  light_ref.id();  light_ref.candela(800).color(c)   // light_ref takes light's setters
```

Every id — `add_view`, `window`, `push_id`, `scoped_id`, `display_name` — is formattable (`add_view("angle##{}", i)`) and understands ImGui's `##`:
the **whole** string is hashed, so `angle##0` and `angle##1` are two views, while what a human reads is `angle`.

A view's camera, its zoom and its accumulated image are keyed by its `view_id`, so they survive the frame that authored them.
The id stack is deliberately **not** seeded by layout nesting: moving a view between containers must not change its id and throw away what it kept.

#### Input

The viewer routes mouse input to the leaf under the cursor, picked in **painter's order** through the plan's `hit_region` parent links.
So a nested view wins over the wrapper containing it, and a shallow overlay still wins over a deep view it covers.
A view whose camera the caller set last frame is skipped, so the two never fight.

- left-drag orbits, middle-drag pans, wheel zooms the **camera**
- **Ctrl+wheel** magnifies the **image** at the cursor instead: it narrows what the leaf samples, never touches a
  camera, and never reaches a trace — so a converged image can be inspected without restarting it.
  Pair it with `sampler_mode::nearest` for a pixel-exact readout.

```cpp
// the whole loop
auto const mesh = sv::mesh{.geometry = sv::triangle_geometry::create_from_positions(positions),  // once: this pins and hashes
                           .attributes = {sv::mesh_attribute::create("base_color", sv::attribute_frequency::per_triangle, colors)},
                           .material = sv::default_material(*sv::acquire_material_library().value())};

for (auto f : sv::interactive("main"))
{
    auto rows = f.window().view().layout_rows({.padding = 8, .spacing = 6});

    auto s = rows.add_view("left").add_scene();
    s.add_rect_light("key", {0, 3, 0}, {0.75f, 0, 0}, {0, 0, 0.75f}).nits(12);
    s.add_mesh(mesh);   // the upload happens here, and only when a hash changed

    // a view whose layer is another layout — its own texture, subdivided again
    auto inner = rows.add_view("right").layout_columns({.border = 2, .border_color = {0.9f, 0.3f, 0.1f, 1}});
    inner.add_view("a");
    inner.add_view("b");
}

// or, with no ceremony at all: the default window's default view's 3D scene
for (auto f : sv::interactive("simple"))
    f.add_scene().add_mesh(mesh);
```

#### Dear ImGui over the window

`f.imgui()` opens imgui for the frame, and the body calls `ImGui::` (and `ImPlot::`, after its own `CreateContext`) directly.
The first call brings the context up; from then on every frame feeds it input and draws the UI over the whole window, after the views.
The built-in cameras skip what imgui wants; `input_events()` still has every event, so a body handling keys itself checks `f.imgui_wants_keyboard()`.
One viewer per process can use it, since imgui keeps one global context; a headless capture draws the UI too.

```cpp
for (auto f : sv::interactive("tool"))
{
    if (f.imgui())
    {
        ImGui::Begin("options");
        ImGui::SliderFloat("exposure", &exposure, -4, 4);
        ImGui::End();
    }
    f.add_scene().add_mesh(mesh);
}
```

### Camera control — orbit and first-person

```cpp
sv::orbit_state                  // { pos3d target; f64 distance; angle_d azimuth, elevation, vertical_fov; }
o.to_camera()                    // -> camera (camera::orbiting plus the fov); orbit_state::from_camera(cam, distance) is the lossy inverse
sv::orbit_camera_controller      // { orbit_state orbit; camera_controller_config config; }
c.handle(sr::input_event) -> bool  // apply one event ALREADY routed to this view; true if the camera actually moved
c.focus_on(pos3d) -> bool        // start a glide to orbit this point at config.focus_approach (0.7) of its depth, view direction kept; false behind the eye
c.update(dt) -> bool             // advance that glide (config.focus_seconds, ease-out); true while moving. A pan cancels it; cancel_focus() too
c.is_focusing()                  // whether update would still move the camera
c.camera() / c.is_dragging()     // the resulting camera / whether a drag is in progress
sv::primary_hit_position(record, pixel, resolution, depth, near) // -> optional<pos3d>: a texel of the trace's primary depth back to world; none = escaped
sv::camera_controller_config     // { f64 orbit_degrees_per_logical_pixel, pan_units_per_logical_pixel, zoom_per_wheel_tick, min_distance, max_distance; angle_d max_elevation; }
```

Left drag orbits, middle drag pans the target (scaled by distance, so one drag covers the same screen fraction at every zoom), the wheel scales the distance geometrically.
**A double-click orbits the surface under the cursor**: `sv::viewer` reads one texel of the trace's primary depth back and calls `focus_on`.
The glide starts a frame or two after the click, and a click on the background moves nothing.
It is **event-driven** — every input carries the motion it caused, and a view that gets no input produces none.
The glide is its one motion over time, so a caller running its own pump calls `update(dt)` every frame; `sv::viewer` does that for you.
`sv::viewer` drives one per view for you; a caller running its own event pump (see `viewer-window-manual-test.cc`) just feeds it `wsys->events()`.

```cpp
sv::camera_style                 // { orbit, fly } — which built-in controller a view's camera is driven by
```

A view picks one with `view.camera_style(...)`, re-asserted every frame.
`sv::viewer` routes that view's events to the chosen controller and calls the fly one's `update(dt)` itself, so neither needs a hand-rolled event pump.
It also calls `release_input()` while the window is unfocused, so a key released out of sight cannot keep the camera flying.

```cpp
sv::fps_state                    // { pos3d position; angle_d yaw, pitch, vertical_fov; } — yaw around +y, 0 looks along +z
s.forward() / s.to_camera()      // -> vec3d view direction / -> camera; fps_state::from_camera(cam) is the exact inverse (roll dropped)
sv::fps_camera_controller        // { fps_state pose; fps_camera_controller_config config; }
c.handle(sr::input_event) -> bool  // apply one event ALREADY routed to this view; true only for a look — a key just arms update()
c.update(dt) -> bool             // integrate the held keys over dt seconds; true if the camera moved. Call EVERY frame, event or not
c.camera() / c.is_looking() / c.is_moving()
c.release_input()                // drop every held key + the look — for a view that lost focus and will never see the key-up
sv::fps_camera_controller_config // { f64 look_degrees_per_logical_pixel, move_units_per_second, fast_multiplier, slow_multiplier, speed_per_wheel_tick,
                                 //   min/max_move_units_per_second; angle_d max_pitch; bool look_requires_button; }
```

Right-drag looks, W/A/S/D move along the view, E/Q rise and fall along world +y, shift accelerates, ctrl slows, and the wheel retunes `move_units_per_second` instead of moving.
Free-flying — no gravity or collision, and forward follows the pitch, so W into a raised view climbs.
Unlike the orbit controller it **integrates over time**, hence the two halves: `handle` for events, `update(dt)` once per frame for the motion they imply.
Set `look_requires_button = false` once the caller has captured the cursor (`sr::window::set_relative_mouse_mode`), so every motion turns the view.
Reachable through `view.camera_style(sv::camera_style::fly)` — a caller does not have to own the loop to use it.

## Gotchas

- **The frame block is a storage buffer's single element**, 256 bytes, mirrored by `tracer.frame_constants` with every pad named on both sides.
- **A shadow ray carries its own minimal payload** (`tracer.shadow_payload`, visibility alone) and its own miss, so a cutout needs an any-hit per payload.
- **A too-small budget thrashes** — a resource whose id a live scene still names must stay resident; if the
  byte budget can't hold a frame's working set, `get_ptr` returns null and the renderer asserts.
- **Every mesh is indexed on the GPU**: a raw triangle list is uploaded with the indices 0, 1, 2, ..., one vertex per corner, so its per-vertex attributes keep their numbering.
  Nothing is de-indexed, and an indexed mesh keeps its shared vertices.
- **An evicted mesh's ranges of the pools are reused only once its frames have retired.**
- **A mesh streams into staging of its own and is copied into its ranges once it landed**, so no stream ever targets a pool, which every frame touches.
- **Calling `view.camera(...)` every frame restarts the accumulation every frame** — by design, since an animated view has no history worth blending.
  Seed with `initial_camera` / `initial_orbit` / `initial_fps` instead for a view that should converge.
- **Nothing about placement may reach a trace.** A `view_data` has no position at all, and a leaf's fit, sampler, zoom and post-process
  parameters never reach an upload — which is why relayout, magnifying, or dragging a wipe slider all leave a converged image alone.
  The one deliberate exception is the resolution, folded into the trace hash explicitly: it reaches the upload only through the camera's
  aspect ratio, so 960x540 and 1920x1080 would otherwise hash identically.
- **Two views may not share a `view_id` within one frame** — they would fight over one camera and one accumulator, so it asserts.
  Wrap the body in `frame::scoped_id(i)`, suffix the id with `##i`, or give them distinct names.
- **A layout does not seed the id stack**, on purpose: relayout must not change a view's id and discard its camera and its converged image.
- **`view.layout_rows()` twice returns the same tree** rather than stacking two layouts — a view holds one layout layer.
  `view.add_scene()` is the opposite: it appends every time, so calling it twice in a frame gives a view two traced layers, of which only the last is visible.
- **A dispatch may not be recorded inside a rendering scope.** dx12 tolerates it, Vulkan does not, and sg now asserts;
  it is why the plan's traces all hoist above every pass.
- **`sg::render_routine::evict(ctx)` no longer restarts anything** — the accumulated images live in the caller's `view_store`, which outlives the routine instance.
  A shader reload still restarts every view, but through the reload generation folded into the trace hash rather than through eviction.
- **The texture `view_renderer::execute` returns is not yours** — it is keyed by `view.id` and may be resized or released by the next `execute` / `store.begin_frame` for that id.
