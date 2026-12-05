#pragma once

#include <clean-core/fwd.hh>
#include <clean-core/record/domain_fwd.hh>
#include <shaped-rendering/fwd.hh>

#include <memory>

/// Aggregate forward declarations for shaped-viewer.
///
/// This is also sv's one door to `<memory>`: sg hands out command lists as `std::unique_ptr<sg::command_list>`, so code holding one includes this header rather than `<memory>` itself.

namespace sv
{
// Vocabulary types (i32/u32/f32/isize/...) available bare inside sv, not leaked globally.
using namespace cc::primitive_defines;

// vocabulary
// GPU resource managers (see resources/resource_managers.hh)
struct resource_budget;
struct manager_config;
struct geometry_range;
struct mesh_record;
struct texture_record;
struct attribute_record;
struct value_summary; // what a texture's texels or an attribute's elements hold, for an emitter's selection weight
struct instance_slot;
struct instance_record;
struct quadric_gpu;  // one quadric as the intersection shader reads it, by PrimitiveIndex() (resources/quadric_data.hh)
struct quadric_data; // what a caller hands the quadric manager
struct quadric_set_record; // one uploaded batch: two buffers and the procedural BLAS over them
enum class residency : u8; // how much of a resource has reached the GPU (resource_managers.hh)
struct work_budget;        // how much follow-up GPU work one epoch may record
struct texture_policy;     // what happens to a texture once it has landed
struct gpu_resource_manager_config;

// The bindless tables sv declares (see resources/bindless_tables.hh)
enum class bindless_table : u8;

// stable identities across frames (stable_id.hh) — one template, one tag per kind
template <class Tag>
struct stable_id;
struct view_id_tag;
struct light_id_tag;
using view_id = stable_id<view_id_tag>;
using light_id = stable_id<light_id_tag>;

struct camera;
struct camera_basis;
enum class projection_kind : u8; // perspective or orthographic (view/camera.hh)
struct camera_projection;
struct camera_matrices;
struct orbit_state;
enum class camera_style;
struct camera_controller_config;
class orbit_camera_controller;
struct fps_state;
struct fps_camera_controller_config;
class fps_camera_controller;
// lights (scene/light.hh) — one record whatever the kind, tagged by the path the tracer takes
enum class light_path : u8;
enum class area_shape : u8;
enum class light_unit : u8;
enum class light_face : u8;
enum class light_shaping_kind : u8;
struct light_shaping;
struct point_payload;
struct area_payload;
struct distant_point_payload;
struct distant_disc_payload;
struct light_emission;
class light;
struct scene_light;
struct background;
enum class studio_setup : u8; // the studio spec's floor or ceiling setup (scene/studio.hh)
enum class studio_view : u8;  // one of the six views of its sheet
struct studio_options;        // what scene_ref::studio sets up
struct dome;                  // an analytic environment: a gradient and soft lobes (scene/background.hh)
struct dome_lobe;             // one von Mises-Fisher lobe of a dome
struct sky_and_sun; // a sky and the sun that lights it, as sv::daylight() hands them back (scene/background.hh)
struct background_gpu;
struct render_settings;
struct screen_ambient_occlusion;  // a raster_bound layer's screen-space ambient occlusion (view/render_settings.hh)
enum class shadow_technique : u8; // how a raster_bound layer finds its shadows (view/render_settings.hh)
struct shadow_settings;           // a raster_bound layer's shadows (view/render_settings.hh)
struct screen_space_reflections;  // a raster_bound layer's mirror reflections (view/render_settings.hh)
struct temporal_antialiasing;     // a raster_bound layer's temporal antialiasing (view/render_settings.hh)
struct traced_indirect;           // a raster_bound layer's traced indirect light (view/render_settings.hh)
enum class render_channel : u32;  // a quantity a traced layer averages beside its image (render_settings.hh)
enum class render_mode : u8; // how a layer is drawn: automatic, one of two path tracers, or raster (render_settings.hh)
struct scene_item;
enum class scene_item_kind : u8; // which arm of a scene_item is live (scene_item.hh)
enum class mesh_lifetime : u8; // whether a mesh's geometry is held by the managers or uploaded for one frame (scene_item.hh)
struct frame_mesh;             // geometry uploaded for one epoch (gpu_resource_manager.hh)
struct triangle_geometry;
struct quadric3;             // a quadric surface, as the 10 entries of the symmetric 4x4 Q (scene/quadric.hh)
struct quadric_primitive;    // one drawn quadric: a surface, a clipper, and the box both are expressed about
struct quadric_hit;          // what a ray hit on one is: how far along, and the normal there
struct arrow_style;          // the three lengths an arrow is drawn from (scene/quadric.hh)
enum class line_ends : u8;   // how a drawn segment is closed at its ends (scene/quadric.hh)
struct line_style;           // how thick a line is drawn, and how its ends are closed
struct vertex_style;         // how add_vertices draws an object's corners (scene/quadric.hh)
struct edge_style;           // how add_edges draws an object's edges, and the joints between them
struct quadric_set;          // a batch of quadrics drawn as one thing (scene/quadric_set.hh)
struct resident_quadric_set; // that batch as resources
enum class scalar_type : u8;
struct attribute_format;
enum class attribute_frequency : u8;
enum class mesh_flag; // per-mesh rendering opt-ins (mesh_flags.hh)
struct mesh_attribute;
enum class texture_channel : u8; // where one component of a sampled attribute comes from (mesh_texture_binding.hh)
struct channel_swizzle;
struct sample_transform;
struct texture_sample_source;
struct mesh_texture_binding;
struct texture_sample;
struct mesh_texture;
struct mesh_attribute_binding;
struct resident_mesh;
struct mesh;

namespace impl
{
struct mesh_gpu_slot;        // what placing a mesh produced, remembered on it (scene/mesh.hh)
struct quadric_set_gpu_slot; // the same for a quadric set (scene/quadric_set.hh)
struct temporal_slot;        // one resource a view keeps across frames (impl/view_state.hh)
} // namespace impl

// asset loading (see asset/)
enum class asset_format : u8;            // the containers asset_loader reads (asset_loader.hh)
enum class frame_generation : u8;        // how tangent frames are obtained (asset_loader.hh)
enum class fbx_material_convention : u8; // how an FBX material's properties are read (asset_loader.hh)
struct tangent_frame_options;
struct asset_loader_config;
struct filesystem_resolver_options;
struct asset_material;
struct asset_node;
struct asset_light;  // one light a file placed (asset/asset_data.hh)
struct asset_camera; // one camera a file placed
struct asset_data;
class asset;
class asset_loader;

namespace impl
{
struct imported_asset; // an import's output, before a library has minted its materials (asset/impl/asset_import.hh)
} // namespace impl

// the material system (see material/)
enum class geometry_kind : u8;           // which geometry a material is resolved against (material/resolve.hh)
struct geometry_view;                    // what resolution needs to know about that geometry
enum class material_frequency : u8;      // where an attribute's value came from; the ORDER is the precedence
enum class material_source_kind : u8;    // a constant, or a uv-sampled texture
enum class attribute_interpolation : u8; // how a mesh-sourced attribute is blended across a hit triangle
struct material_signature_entry;         // one attribute a material type requires
struct material_attribute_binding;       // one attribute a material overrides
struct material_type;                    // a family of materials: signature + shader fragment
struct material_type_description;        // what material_type::create builds one from, field by field
struct material;                         // one instance of a type, with some attributes bound
struct resolved_attribute;
struct resolved_material;           // a type + material + mesh resolved down the frequency chain
enum class material_slot_kind : u8; // what one field of a per-instance parameter block holds
struct material_slot;
struct material_parameter_layout; // the parameter block one permutation reads
enum class material_value_kind : u32;
struct material_opacity;         // where a permutation's cutout opacity lives, for the one generic reader
struct material_emission_factor; // where one factor of a permutation's emission lives
struct material_emission;  // where a permutation's emission lives, which is what lets its instances light the scene
struct material_secondary; // where a permutation's base color, roughness and metalness live, which a secondary hit reads
struct generated_material_shader; // that permutation as an SGL hit group, plus its layout
struct material_shader_options;
class material_library;

// 2D vector content, built once and instanced (drawing/, libs/graphics/shaped-viewer/docs/canvas.md)
struct fill_style;
struct stroke_style;
struct frame_2d; // where one drawing lands inside another
class drawing;
class drawing_set;
enum class drawing_id : u32;     // a drawing's index in its set
enum class drawing_set_id : u32; // an acquired set, minted by the drawing manager
struct drawing_set_record;
class drawing_manager;
enum class corner : u8;
struct instance_2d;
struct instance_3d;
struct drawing_placement;
struct backdrop; // a canvas's frosted glass: the image under it, blurred
struct decal;                        // a drawing projected onto whatever traced surface its box reaches
struct decal_placement;              // a decal as a layer keeps it, resolved to its records in the decal atlas
enum class drawing_job_kind : u8;    // a layer's drawings, annotations, or title strips
enum class annotation_side : u8;     // where an annotation's box goes relative to its anchor
enum class annotation_occluded : u8; // what an annotation draws while its anchor is hidden
enum class leader_shape : u8;        // straight or elbow
struct leader_style;
struct annotation_style;
struct annotation_record; // an annotation as a layer keeps it, placed on screen by the plan
class font;               // a TrueType face and its hash, the content text is drawn from
struct text_style;        // a string's font, size, layout and color
namespace impl
{
struct drawing_set_gpu_slot;
}

// the per-frame description
enum class layer_kind : u8;
enum class layer_blend : u8;
struct layer;
struct temporal_input;
struct refresh_policy;
struct view_data;
struct viewer_definition;

/// What every view keeps across frames — cameras, placements and textures alike, keyed by view_id (view_store.hh).
class view_store;

/// A view's slot in the frame's view pool — `viewer_definition::views`, which a layout leaf and the plan both name it by.
///
/// Distinct from `view_id`, the identity a view keeps across frames: this only says where the view sits in *this* frame.
/// Strongly typed for the reason `layout_node_id` is — a definition and a plan are full of other u32 indices (node,
/// target, trace, hit region) that a raw view index silently converts into.
enum class view_index : u32;

// resource upload data + ids + managers
struct triangle_data;
struct indexed_triangle_data;
struct texture_data;
// the resource ids are defined at the bottom of this header, since they carry an `invalid` enumerator
enum class mesh_id : u32;
enum class quadric_set_id : u32;
enum class material_type_id : u32;
enum class material_id : u32;
enum class tlas_id : u32;
enum class texture_id : u32;
enum class buffer_id : u32;
enum class attribute_id : u32;
enum class instance_id : u32;
class mesh_manager;
class quadric_manager;
class texture_manager;
class attribute_manager;
// The class-key must match the definition: the Microsoft ABI mangles struct and class differently, so a
// mismatch here links a TU that only saw this declaration against a symbol nobody defines.
class gpu_resource_manager;
class bound_resources; // the manager's tables, snapshotted and locked for one recording
class declared_tables; // every table declared on one bind point, in force while it lives

// render plan
enum class draw_kind : u8;
enum class draw_source_kind : u8;
enum class diagnostic_reason : u8;
struct draw_source;
struct layout_draw;
struct plan_target;
struct plan_trace;
struct plan_drawing_job;
struct plan_temporal;
struct hit_region;
struct plan_diagnostic;
struct view_history_entry;
struct view_history;
struct render_plan;
/// Which window a layout is being drawn for.
///
/// Windows differ in backbuffer format and, later, in color space, so a routine that serves several keys its pipelines
/// by this alongside the format.
/// One window is `window_id{0}`.
enum class window_id : u32;
struct plan_textures;
class layout_routine;
class depth_fill_routine; // a depth target filled from the trace's primary-hit depth

struct plan_resources;

namespace impl
{
struct layout_pipeline_key;
struct resolved_view; // a layer resolved to what a trace binds (rendering/impl/resolved_view.hh)
} // namespace impl

// rendering
struct material_permutation; // one permutation generated + compiled (resources/material_shader_cache.hh)
class material_shader_cache;
struct pt_light_table;           // the lights one trace samples, grouped by path (rendering/pathtrace_routine.hh)
enum class light_selection : u8; // how next-event estimation picks among a table's lights (rendering/pathtrace_routine.hh)
struct pt_trace_desc;
struct stand_in_report; // what a frame bound in place of permutations not compiled (rendering/stand_in_report.hh)
class pathtrace_routine;
struct wavefront_state;          // the wavefront tracer's path state for one view (rendering/traced_group.hh)
struct wavefront_trace_desc;     // one wavefront frame (rendering/wavefront_routine.hh)
enum class wavefront_stage : u8; // what a wavefront frame's timestamps divide it into (rendering/wavefront_routine.hh)
struct wavefront_timing;         // one wavefront frame's stage timestamps (rendering/wavefront_routine.hh)
class wavefront_routine;
struct raster_gbuffer; // what a raster frame writes: the image and the primary hit's G-buffer (rendering/raster_routine.hh)
struct raster_draw;             // one draw of a raster frame (rendering/raster_routine.hh)
struct raster_frame_desc;       // one raster frame (rendering/raster_routine.hh)
enum class raster_culling : u8; // how far a raster frame culls (rendering/raster_routine.hh)
enum class raster_shading : u8; // which pixel stage a raster frame's shading draws run (rendering/raster_routine.hh)
struct raster_thin_targets;     // the hybrid's thin G-buffer (rendering/raster_routine.hh)
struct raster_scratch;          // a raster frame's depth buffer and depth pyramid (rendering/raster_routine.hh)
class raster_routine;
struct raster_bound_frame_desc; // one bound raster frame (rendering/raster_bound_routine.hh)
class raster_bound_routine;
enum class hybrid_lighting : u8; // where a hybrid frame lights its primary hits (view/render_settings.hh)
enum class still_denoise : u8; // what denoises a still image once the temporal member hands over (view/render_settings.hh)
enum class environment_estimate : u8; // how a traced layer estimates its environment's diffuse light (view/render_settings.hh)
struct hybrid_frame_desc;             // one hybrid frame (rendering/hybrid_routine.hh)
class hybrid_routine;
class view_renderer;
class viewer_renderer;

// immediate-mode viewer
struct viewer_config;
class viewer;
class frame;
class frame_scope;
class id_scope;
class frame_range;
class frame_iterator;
struct frame_sentinel;
class async_frames; // interactive_async's awaited frame loop, the one a browser page runs (interactive.hh)

// capturing a run to an image (see capture.hh); the protocol itself is sr::capture_request
struct capture_context;

// a render that settles inside one call and hands its image back (see settled.hh)
struct settled_options;
struct settled_image;
struct settled_channel;

namespace impl
{
class capture_session;
struct settled_landing; // where a settled render's readback lands (impl/settled_landing.hh)
} // namespace impl

// authoring handles (see refs.hh) — all non-owning {frame*, index} pairs
class mesh_ref;
class quadric_ref;  // one quadric batch placed in a scene (refs.hh)
class vertices_ref; // an object's vertices added to a scene, restylable until the frame ends (refs.hh)
class edges_ref;    // its edges, the same way
class faces_ref;    // its faces, the same way
class light_ref;
class scene_ref;
class canvas_ref; // a 2D layer of a view, where drawings are instanced in pixels (refs.hh)
class leaf_ref;
class layout_ref;
class view_ref;
class window_ref;

template <class Derived>
struct view_api;
template <class Derived>
struct window_api;

/// The name of the window a frame creates when a caller never asks for one by name.
inline constexpr char const* default_window_name = "window";

// layout
struct box_insets;
struct box_style;
struct grid_params;
struct grid_dims;
enum class layout_kind : u8;
enum class fit_mode : u8;
enum class sampler_mode : u8;
struct relative_placement;
struct layout_leaf;
struct layout_node;
struct layout_tree;
struct resolved_item;
struct layout_solution;

/// A node's slot in a `layout_tree`, and the "no node" sentinel.
///
/// Here rather than in layout_tree.hh because a layer references a node without needing the tree's shape.
/// Strongly typed because the plan is full of other u32 indices — target, trace, hit region — that a raw node index
/// silently converts into.
enum class layout_node_id : u32;
inline constexpr layout_node_id invalid_node = layout_node_id(-1);

// post-processing
enum class post_process_kind : u8;
struct post_process;

/// The domain every recording site in shaped-viewer is attributed to.
CC_REC_DECLARE_DOMAIN(g_rec_domain);
} // namespace sv

/// Strongly-typed resource handles a scene item references.
///
/// Each is an opaque integer newtype minted by the matching manager (see resources/resource_managers.hh).
/// A scene item names *what* it draws by id, and the renderer resolves the id to the concrete GPU resource through the managers.
/// Being `enum class`, they hash and compare out of the box, so they key a cc::map with no extra boilerplate.
///
/// `invalid` (`u32(-1)`, all bits set) is the reserved null id every manager skips when handing ids out.
/// The managers mint from 0 upward, so 0 is a usable id and only the top of the range is the sentinel.
enum class sv::mesh_id : sv::u32
{
    invalid = u32(-1)
};

/// A drawing's index in the `drawing_set` that minted it.
enum class sv::drawing_id : sv::u32
{
    invalid = u32(-1)
};

/// Names one acquired drawing set — where its drawings' records sit in the drawing manager's atlas.
/// Minted by the drawing manager, keyed on the set's own content hash.
enum class sv::drawing_set_id : sv::u32
{
    invalid = u32(-1)
};

/// Names one uploaded quadric batch — the primitives, their AABBs, and the procedural BLAS over them.
/// Minted by the quadric manager, keyed on the set's own content hash.
enum class sv::quadric_set_id : sv::u32
{
    invalid = u32(-1)
};

/// Names one material TYPE — a family of materials, PBR or unlit — minted by `material_library::register_type`.
enum class sv::material_type_id : sv::u32
{
    invalid = u32(-1)
};

/// Names ONE material definition — how a mesh is drawn — rather than a per-triangle array of them.
///
/// This is the thin handle an `sv::resident_mesh` carries: the definition lives outside the mesh and is shared across many.
/// It is what gives a mesh's attributes, parameters, textures and flags their meaning.
/// Minted by `material_library::acquire`, and never evicted — a slot in GPU memory outlives the frame that wrote it.
enum class sv::material_id : sv::u32
{
    invalid = u32(-1)
};

enum class sv::tlas_id : sv::u32
{
    invalid = u32(-1)
};

enum class sv::texture_id : sv::u32
{
    invalid = u32(-1)
};

enum class sv::buffer_id : sv::u32
{
    invalid = u32(-1)
};

/// Names one uploaded mesh attribute — the bytes plus the bindless element they are read through.
/// Minted by `attribute_manager::acquire`, keyed on the attribute's own content hash.
enum class sv::attribute_id : sv::u32
{
    invalid = u32(-1)
};

/// Names one material parameter block — what a generated shader reads per instance.
/// Minted by `gpu_resource_manager::acquire_instance`, keyed on a resolved material's `parameter_key`.
enum class sv::instance_id : sv::u32
{
    invalid = u32(-1)
};
