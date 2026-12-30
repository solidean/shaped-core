#pragma once

#include <clean-core/common/utility.hh> // cc::forward
#include <clean-core/error/optional.hh>
#include <clean-core/string/format.hh>
#include <clean-core/string/string_view.hh>
#include <shaped-viewer/drawing/font.hh>
#include <shaped-viewer/drawing/instance.hh>
#include <shaped-viewer/fwd.hh>
#include <shaped-viewer/layout/box_style.hh>
#include <shaped-viewer/layout/layout_tree.hh>
#include <shaped-viewer/scene/quadric.hh>
#include <shaped-viewer/scene/studio.hh>
#include <shaped-viewer/scene/tg_objects.hh>
#include <shaped-viewer/view/view_data.hh>
#include <typed-geometry/scalar/angle.hh>

#include <type_traits>

/// The authoring handles a caller actually touches.
///
/// Every one of them is a non-owning `{frame*, index}` pair: the frame owns the pools, and a handle only names a slot
/// in them.
/// So they copy freely, none of them is a scope guard, and none may outlive the frame that made it.
///
/// Nesting is expressed by *holding* a handle rather than by an open-container stack: `r.add_view("a")` puts a view in
/// `r` whatever else happened in between, which is what lets two layouts be filled in any order.

/// One mesh placed in a scene.
///
/// Handed back by `scene_ref::add_mesh` so the placement can still be changed after the fact — and so per-kind
/// modification has a type to grow on, rather than every scene call funnelling through one builder.
class sv::mesh_ref
{
public:
    mesh_ref(frame* f, view_index view, u32 layer, u32 item) : _frame(f), _view(view), _layer(layer), _item(item) {}

    /// Where this placement puts the mesh, overriding the transform the mesh itself carries.
    void transform(tg::affine_transform3f const& t);

    /// Whether the camera's own rays meet this placement, true unless set — see `scene_item::visible_to_camera`.
    /// Hidden, it still casts shadows and bounces light, as a floor that is composited in later wants.
    void visible_to_camera(bool visible);

private:
    [[nodiscard]] scene_item& target() const;

    frame* _frame = nullptr;
    view_index _view = view_index(0);
    u32 _layer = 0;
    u32 _item = 0;
};

/// One quadric batch placed in a scene — the counterpart of `mesh_ref`, handed back by `scene_ref::add_quadrics`.
///
/// **A handle to an empty batch names no item**, since an empty set draws nothing and is not placed at all.
/// Every method on it is then a no-op rather than an error, so a caller can place and transform in one expression
/// without asking first whether there was anything to place.
class sv::quadric_ref
{
public:
    /// The item index an empty batch is handed back under — see the note above.
    static constexpr u32 no_item = u32(-1);

    quadric_ref(frame* f, view_index view, u32 layer, u32 item) : _frame(f), _view(view), _layer(layer), _item(item) {}

    /// Where this placement puts the batch, overriding the transform the set itself carries.
    /// A no-op on a handle to an empty batch.
    void transform(tg::affine_transform3f const& t);

    /// Whether the camera's own rays meet this placement — see `mesh_ref::visible_to_camera`.
    void visible_to_camera(bool visible);

private:
    [[nodiscard]] scene_item& target() const;

    frame* _frame = nullptr;
    view_index _view = view_index(0);
    u32 _layer = 0;
    u32 _item = 0;
};

/// An object's vertices, added by `scene_ref::add_vertices`.
///
/// **Nothing is drawn until the frame ends**, so until then the setters still change how: the geometry was taken at the
/// call, the style and the material are read at the flush.
class sv::vertices_ref
{
public:
    vertices_ref(frame* f, u32 shape) : _frame(f), _shape(shape) {}

    vertices_ref& style(vertex_style const& s);
    vertices_ref& radius(float r);
    vertices_ref& material(material_id m);

private:
    frame* _frame = nullptr;
    u32 _shape = 0;
};

/// An object's edges, added by `scene_ref::add_edges` — restylable until the frame ends, as `vertices_ref` is.
class sv::edges_ref
{
public:
    edges_ref(frame* f, u32 shape) : _frame(f), _shape(shape) {}

    edges_ref& style(edge_style const& s);
    edges_ref& radius(float r);
    edges_ref& vertex_radius(float r);
    edges_ref& vertices(bool joined);
    edges_ref& ends(line_ends e);
    edges_ref& material(material_id m);

private:
    frame* _frame = nullptr;
    u32 _shape = 0;
};

/// An object's faces, added by `scene_ref::add_faces` — its material can change until the frame ends.
class sv::faces_ref
{
public:
    faces_ref(frame* f, u32 shape) : _frame(f), _shape(shape) {}

    faces_ref& material(material_id m);

private:
    frame* _frame = nullptr;
    u32 _shape = 0;
};

/// One light in a scene — the counterpart of `mesh_ref`, handed back by `scene_ref::add_light`.
///
/// It indexes the caller's light list, in the order the lights were added, and never the GPU buffer, which the renderer
/// is free to reorder.
/// The setters forward to `sv::light`'s, so `scene.add_spot_light(...).candela(800)` reads like building the light.
class sv::light_ref
{
public:
    light_ref(frame* f, view_index view, u32 layer, u32 light) : _frame(f), _view(view), _layer(layer), _light(light) {}

    /// The identity this light keeps across frames.
    [[nodiscard]] light_id id() const;

    /// Replaces the whole light, keeping its id.
    void light(sv::light const& l);

    light_ref& candela(f32 value);
    light_ref& lux(f32 value);
    light_ref& nits(f32 value);
    light_ref& lumens(f32 value);
    light_ref& color(tg::vec3f c);
    light_ref& exposure(f32 stops);
    light_ref& face(light_face f);
    light_ref& cone(tg::angle_f inner_half_angle, tg::angle_f outer_half_angle);
    light_ref& spread(tg::angle_f half_angle);
    light_ref& visible_to_camera(bool visible = true);
    light_ref& casts_shadows(bool casts);

private:
    [[nodiscard]] scene_light& target() const;

    frame* _frame = nullptr;
    view_index _view = view_index(0);
    u32 _layer = 0;
    u32 _light = 0;
};

/// A 3D scene layer of a view — where geometry and lights go.
class sv::scene_ref
{
public:
    scene_ref(frame* f, view_index view, u32 layer) : _frame(f), _view(view), _layer(layer) {}

    /// Places a mesh in the scene, at the transform the mesh carries.
    ///
    /// The geometry, the attributes and the textures are uploaded here, keyed by the content hashes the mesh already
    /// carries — so calling this every frame with an unchanged mesh uploads nothing and stays O(1).
    /// Each attribute of the material's signature resolves through the material and the mesh, the finer source winning,
    /// and its declared default applies only where neither supplies one.
    mesh_ref add_mesh(sv::mesh const& mesh);

    /// The same, with the geometry's lifetime chosen: `mesh_lifetime::frame` uploads it inline for this frame alone (see `sv::mesh_lifetime`).
    mesh_ref add_mesh(sv::mesh const& mesh, mesh_lifetime lifetime);

    /// The same for a mesh already made of resources — nothing to look up, since its ids are minted.
    /// This is the path a compute-produced geometry takes, and the one to prefer when the same mesh is placed many times.
    mesh_ref add_mesh(sv::resident_mesh const& mesh);

    /// Places a batch of analytic quadrics in the scene, at the transform the set carries.
    ///
    /// The primitives, the attributes and the procedural BLAS are acquired here, keyed by the content hash the set already
    /// carries — so calling this every frame with an unchanged set uploads nothing and stays O(1).
    /// See libs/graphics/shaped-viewer/docs/quadrics.md.
    quadric_ref add_quadrics(sv::quadric_set const& set);

    /// The same for a batch already made of resources — nothing to look up, since its ids are minted.
    quadric_ref add_quadrics(sv::resident_quadric_set const& set);

    /// Adds one sphere to this scene's implicit quadric batch, drawn with `material`.
    ///
    /// Sugar over `add_quadrics`: the frame owns one set per (view, layer, material) and this appends to it, which is what
    /// makes drawing three spheres cost three lines rather than a set a caller has to hold.
    ///
    /// **The implicit set hashes its CONTENTS**, so an unchanged frame still uploads nothing — the property the explicit
    /// form has, kept rather than traded away for the convenience.
    /// What it does cost is re-hashing the batch each frame, which is cheap against uploading it and is not free.
    void add_sphere(tg::sphere3f const& sphere, material_id material = material_id::invalid);

    /// The same for a segment drawn in `style` — see `sv::line_style`.
    ///
    /// `style.ends` picks what closes it: `round` is a capsule (three primitives), `flat` a capped cylinder (one), and
    /// `open` an uncapped tube (one), which is what a mesh's edges want since their joints already carry vertex spheres.
    void add_line(tg::segment3f const& segment, line_style const& style, material_id material = material_id::invalid);

    /// The same at `radius`, with the default ends.
    void add_line(tg::segment3f const& segment, float radius, material_id material = material_id::invalid);

    /// Adds a cone whose base disc is the circle of radius `base_radius` about `base_to_apex.pos0`, tipped at `pos1`.
    /// `capped` draws that base disc; without it the cone is open and shows its own interior.
    void add_cone(tg::segment3f const& base_to_apex,
                  float base_radius,
                  material_id material = material_id::invalid,
                  bool capped = true);

    /// Adds an arrow from `segment.pos0` to `segment.pos1`, drawn with `material` — a shaft and a head, so two primitives.
    ///
    /// The tip is exactly `segment.pos1`: the head is taken out of the segment rather than added past its end, so an arrow
    /// between two points measures the distance between them.
    /// This overload takes every length from the arrow's own, at 2% of it for the shaft radius.
    void add_arrow(tg::segment3f const& segment, material_id material = material_id::invalid);

    /// The same with the shaft radius given and the head scaled to it — what a field of arrows that must look alike wants,
    /// since then only their LENGTH differs.
    void add_arrow(tg::segment3f const& segment, float shaft_radius, material_id material = material_id::invalid);

    /// The same with all three lengths given — see `sv::arrow_style`.
    void add_arrow(tg::segment3f const& segment, arrow_style const& style, material_id material = material_id::invalid);

    /// Draws a sphere on each of `obj`'s vertices — any tg object with `vertices()`, in any scalar.
    /// It lands in the frame's implicit batch for its material, as `add_sphere` does, once the frame ends; the ref restyles it until then.
    template <class Obj>
        requires has_tg_vertices<Obj>
    vertices_ref add_vertices(Obj const& obj, vertex_style const& style = {}, material_id material = material_id::invalid)
    {
        auto const v = impl::vertices_f32(obj);
        return _add_vertices(cc::span<tg::pos3f const>(v.data(), v.size()), style, material);
    }

    /// Draws a tube along each of `obj`'s edges, joined by a sphere on each of its vertices — see `sv::edge_style`.
    /// Any tg object with `edges()`, in any scalar; restylable until the frame ends.
    template <class Obj>
        requires has_tg_edges<Obj>
    edges_ref add_edges(Obj const& obj, edge_style const& style = {}, material_id material = material_id::invalid)
    {
        auto const e = impl::edges_f32(obj);
        auto const edges = cc::span<tg::segment3f const>(e.data(), e.size());
        if constexpr (has_tg_vertices<Obj>)
        {
            auto const v = impl::vertices_f32(obj);
            return _add_edges(edges, cc::span<tg::pos3f const>(v.data(), v.size()), style, material);
        }
        else
            return _add_edges(edges, {}, style, material);
    }

    /// Draws `obj`'s faces as triangles — any tg object with `faces()`, or a triangle or quad itself, in any scalar.
    /// Every face call of one material in this layer becomes one mesh when the frame ends; the ref can change the material until then.
    template <class Obj>
        requires has_tg_faces<Obj>
    faces_ref add_faces(Obj const& obj, material_id material = material_id::invalid)
    {
        auto triangles = cc::vector<tg::triangle3f>();
        impl::append_faces(obj, triangles);
        return _add_faces(triangles, material);
    }

    /// Adds a light under `id`, which is what it is known by across frames.
    ///
    /// The id is hashed under the frame's id stack, exactly as a view's is, so a loop of lights is scoped the way a loop
    /// of views is: `f.scoped_id(i)` around the body, or a `##i` suffix.
    /// Two lights with one id in one scene layer assert, since they would share whatever the renderer keeps per light.
    ///
    /// A layer with no lights is still lit: it is traced under its `fallback_light`, a sun by default, which
    /// `fallback_light(cc::nullopt)` turns off.
    light_ref add_light(cc::string_view id, sv::light const& light);

    /// Sugar over `add_light` with the matching `sv::light` factory; chain the setters on the result.
    light_ref add_point_light(cc::string_view id, tg::pos3f position);
    light_ref add_spot_light(cc::string_view id,
                             tg::pos3f position,
                             tg::vec3f direction,
                             tg::angle_f outer_half_angle,
                             tg::angle_f inner_half_angle = {});
    light_ref add_rect_light(cc::string_view id, tg::pos3f center, tg::vec3f half_extent_u, tg::vec3f half_extent_v);
    light_ref add_directional_light(cc::string_view id, tg::vec3f direction);
    light_ref add_sun_light(cc::string_view id,
                            tg::vec3f direction,
                            tg::angle_f angular_diameter = tg::angle_f::make_from_degree(0.53f));

    /// The light this layer is traced under when it has none of its own — `sv::default_fallback_light()` unless set.
    /// `cc::nullopt` turns it off, and the layer is lit by its background alone.
    void fallback_light(cc::optional<sv::light> const& light);

    /// The environment a missed ray sees.
    void background(sv::background const& bg);

    /// Sample counts and bounce limits for this layer's trace.
    void settings(render_settings const& s);

    /// Lights this layer as the studio spec does: the dome as its background and no fallback light, its display exposed
    /// and neutral, and the floor placed unless the setup hangs the asset — see `sv::studio_options`.
    ///
    /// Call it after `settings`, which replaces the display it sets; call it every frame, like the rest of the scene.
    /// The lobes turn with the view's camera, unless `options.lights_from` holds them still.
    void studio(studio_options const& options = {});

    /// Instances drawing `id` of `set` in this scene, in world units — see `sv::instance_3d`.
    ///
    /// The set is acquired whole on first use, keyed by its content hash, so placing an unchanged set every frame uploads
    /// nothing.
    /// A drawing is drawn after the trace: geometry in front of it hides it, and it casts no shadow and shows in no
    /// reflection.
    void add_drawing(drawing_set const& set, drawing_id id, instance_3d const& instance);

    /// The same for a lone drawing, acquired as a one-element set of its own.
    void add_drawing(drawing const& d, instance_3d const& instance);

    /// Projects drawing `id` of `set` onto this scene's traced surfaces, as part of their material — see `sv::decal`.
    ///
    /// Unlike a drawing, a decal is traced: it is lit and shadowed with the surface it lies on, curves with it, and
    /// shows in reflections.
    /// Every hit of the trace tests every decal of the layer, so a layer carries tens of them, not thousands.
    /// The set is acquired into the drawing manager's decal atlas, apart from the same set drawn as an instance.
    void add_decal(drawing_set const& set, drawing_id id, sv::decal const& decal);

    /// The same for a lone drawing.
    void add_decal(drawing const& d, sv::decal const& decal);

    /// Sets the UTF-8 `text` in `style` and places it on the plane `instance` spans, its box's top-left at `at`.
    /// The style's size is in world units here, so a label one tenth of a unit tall is `{.size = 0.1f}`.
    /// One drawing per glyph, from the font's glyph sets — see `sv::font`.
    void add_text(cc::string_view text, instance_3d const& instance, text_style const& style = {});

    /// A label flat on screen at the scene point `anchor`: the UTF-8 `text` in a box, a marker on the point, and a
    /// leader between them, all in logical pixels and drawn over the scene.
    ///
    /// The box moves with the anchor every frame, on the side `style.side` names and kept inside the view.
    /// Whether the anchor is hidden is decided on the GPU by the trace's depth at the anchor, once for the whole label,
    /// so a label is never cut where it crosses a silhouette; `style.occluded` says what it draws then.
    /// An anchor behind the camera or outside the view draws nothing.
    void add_annotation(tg::pos3f anchor, cc::string_view text, annotation_style const& style = {});

private:
    [[nodiscard]] layer& target() const;

    vertices_ref _add_vertices(cc::span<tg::pos3f const> points, vertex_style const& style, material_id material);
    edges_ref _add_edges(cc::span<tg::segment3f const> edges,
                         cc::span<tg::pos3f const> vertices,
                         edge_style const& style,
                         material_id material);
    faces_ref _add_faces(cc::span<tg::triangle3f const> triangles, material_id material);

    frame* _frame = nullptr;
    view_index _view = view_index(0);
    u32 _layer = 0;
};

/// A 2D layer of a view — where drawings are instanced in the view's logical pixels, y down.
///
/// Nothing occludes what a canvas draws, and later instances draw over earlier ones.
/// A logical pixel is the window's display scale in texture pixels, so a drawing keeps its physical size on any display.
class sv::canvas_ref
{
public:
    canvas_ref(frame* f, view_index view, u32 layer) : _frame(f), _view(view), _layer(layer) {}

    /// Instances drawing `id` of `set` — see `sv::instance_2d`.
    /// The set is acquired whole on first use, keyed by its content hash, so an unchanged set every frame uploads nothing.
    void add_drawing(drawing_set const& set, drawing_id id, instance_2d const& instance);

    /// The same for a lone drawing, acquired as a one-element set of its own.
    void add_drawing(drawing const& d, instance_2d const& instance);

    /// Sets the UTF-8 `text` in `style`, its box's top-left at `instance.at` — or, from another corner, its box's far
    /// edges that far in.
    /// The style's size is in logical pixels, 14 by default; one drawing per glyph, from the font's glyph sets.
    void add_text(cc::string_view text, instance_2d const& instance, text_style const& style = {});

    /// The same at `at`, unscaled.
    void add_text(cc::string_view text, tg::pos2f at, text_style const& style = {})
    {
        add_text(text, instance_2d{.at = at}, style);
    }

private:
    [[nodiscard]] layer& target() const;

    frame* _frame = nullptr;
    view_index _view = view_index(0);
    u32 _layer = 0;
};

/// One view: a texture, and everything that goes into it.
///
/// Its layout layer is reached lazily — `layout_rows()` opens one the first time it is asked for — while `add_scene()`
/// appends a scene layer every time it is called.
///
/// Declared before the layout handles that hand one back, so their formatted `add_view` overloads can be written
/// inline.
class sv::view_ref
{
public:
    view_ref(frame* f, view_index view) : _frame(f), _view(view) {}

    /// Appends a 3D scene layer to this view.
    ///
    /// A traced layer writes no alpha, so it is forced to `layer_blend::replace`: a second scene layer overwrites the
    /// first rather than compositing over it (issue: feat-sv-traced-layer-alpha).
    /// Until that lands, calling this twice in a frame is legal but only the last layer is visible.
    [[nodiscard]] scene_ref add_scene();

    /// Appends a 2D canvas layer to this view, drawn over the layers before it.
    /// Like `add_scene`, every call appends one, so call it once and keep the handle.
    [[nodiscard]] canvas_ref add_canvas();

    /// Fills this view with a layout tree, created on first use.
    /// `rows` stacks its children top to bottom, `columns` side by side; the params overload pins one dimension and
    /// derives the other, so `{.cols = 3}` fills rows of three.
    [[nodiscard]] layout_ref layout_rows(box_style style = {});
    [[nodiscard]] layout_ref layout_columns(box_style style = {});
    [[nodiscard]] layout_ref layout_grid(int cols, int rows, box_style style = {});
    [[nodiscard]] layout_ref layout_grid(grid_params params, box_style style = {});
    [[nodiscard]] layout_ref layout_auto_grid(box_style style = {}, grid_params params = {});

    /// The camera this view is drawn from, this frame.
    /// Setting it every frame means the caller owns it: the built-in controller leaves this view alone.
    void camera(sv::camera const& cam);

    /// The camera this view starts at, applied only the first time this id is seen.
    /// After that whatever the user orbited it to wins.
    void initial_camera(sv::camera const& cam);
    void initial_orbit(orbit_state const& o);

    /// Puts the orbit controller at `o` now, as `initial_orbit` does on a view's first frame, cancelling any glide in progress.
    /// Called once, it is a jump the user keeps orbiting from; called every frame, it pins the camera as `camera` would.
    void reset_orbit(orbit_state const& o);

    /// The pose a FLY view starts at, applied only the first time this id is seen — `initial_orbit`'s counterpart.
    /// Seeding the fly controller directly rather than going through a camera is what keeps the yaw and pitch exact: a
    /// camera round-trips them through a basis, and a straight-down pitch has no unique yaw to recover.
    void initial_fps(fps_state const& pose);

    /// Tells this view that its camera jumped rather than moved, so nothing from the last frame reprojects.
    ///
    /// A temporal denoiser carries its history ACROSS camera motion — that is what it is for — and reprojects it
    /// through the motion guide.
    /// A cut breaks that: the previous frame shows a different part of the scene, so every reprojection lands on
    /// unrelated pixels and the history smears across the new image for as long as it takes to age out.
    /// Call this on a teleport, a camera switch, or a jump to a bookmarked pose; ordinary orbiting and flying need it
    /// no more than a scene edit does.
    ///
    /// **It is also how a view learns the scene was replaced**, a different model loaded in place of the last.
    /// Nothing restarts the history on its own: meshes and lights coming and going, edits and animation are all followed per pixel.
    /// The denoiser rebuilds it only for a new resolution or member, which a stream cannot carry across.
    ///
    /// It leaves the progressive mean untouched, since that already restarts on any camera change.
    /// What it drops even when the camera does not move is every slot's denoise history and the motion guide's previous
    /// camera, so the next move starts SVGF cold.
    /// The request survives until a frame actually traces this view, so cutting a throttled view is not lost.
    /// A view whose layers do not denoise has no history to cut, and the call then does nothing.
    void camera_cut();

    /// Pins this view to a fixed pixel resolution instead of taking the rect it lands in.
    void resolution(tg::vec2i r);

    /// How often this view re-renders, as a fraction of the loop's rate: 1 every frame, 0.5 every second frame.
    void refresh_rate(float rate);

    /// Offers this view for dragging: Ctrl + left-drag lifts it out of the layout and floats it over the window.
    ///
    /// Opt-in because the caller rebuilds the tree every frame, so the viewer may only restructure what it was told it may.
    /// Once lifted, the view is placed by a fraction of the window rather than by the layout: its siblings tile as if
    /// it were absent, and it draws in front.
    /// Re-assert it every frame; dropping the call leaves the view where it was but stops it being draggable.
    void movable(bool v = true);

    /// Which built-in controller drives this view's camera — orbit by default.
    ///
    /// Re-assert it every frame, like `movable`: the viewer reads the previous frame's answer when it routes input, so a
    /// call that stops being made hands the view back to the orbit controller.
    /// The camera survives the switch — the incoming controller is seeded from where the outgoing one left it.
    void camera_style(sv::camera_style style);

    /// What this view is called where a human reads it, which defaults to `display_name_of(id)` — the id up to its
    /// `##`.
    ///
    /// It is persistent, like the camera: set once and it survives every later frame that does not set it again.
    /// Setting an empty name restores the default rather than leaving the view nameless.
    /// A layout leaf showing this view draws it in its title strip; the window's own view is named by the window.
    void display_name(cc::string_view name);

    template <class Arg0, class... Args>
    void display_name(cc::format_string<std::type_identity_t<Arg0>, std::type_identity_t<Args>...> fmt,
                      Arg0&& arg0,
                      Args&&... args)
    {
        display_name(cc::format(fmt, cc::forward<Arg0>(arg0), cc::forward<Args>(args)...));
    }

    [[nodiscard]] cc::string_view display_name() const;

    /// The fewest samples per pixel this view's SLOWEST traced layer holds in its accumulated image.
    ///
    /// Samples rather than frames, because what a frame holds is not fixed: a megakernel frame holds `samples_per_pixel`,
    /// and a wavefront frame whatever its rounds finished, which depends on how fast the GPU is.
    /// A wavefront layer's count reads back from the GPU, so it trails the image by a frame or more.
    ///
    /// The lowest across every traced layer rather than one layer's, because a view is only as converged as its worst
    /// one, and layer 0 is frequently not traced at all — a layout or a ui layer below the scene puts the trace at
    /// index 1, and reading layer 0 then reports 0 forever.
    ///
    /// It is 0 on any frame that restarts the accumulation, which is any frame changing what the image depends on —
    /// the camera, the scene, the resolution, or a shader reload.
    /// So a caller watching it needs no "has anything changed" rule of its own; this counter already is one.
    /// 0 for a view with no traced layer, which is indistinguishable from one that just restarted —
    /// `is_accumulation_converged` is what tells those apart.
    [[nodiscard]] u32 accumulated_samples() const;

    /// Whether every traced layer of this view holds `samples` per pixel, or has stopped climbing and never will.
    ///
    /// **This is what a caller waiting for a converged image should ask**, rather than comparing the counter itself.
    /// A layer stops at its sample target, the smaller of `sv::accumulation_sample_cap` and `viewer_definition::sample_target`,
    /// so a count above it is one the counter can never reach: asking for 20000 samples and waiting on
    /// `accumulated_samples() >= 20000` waits forever on an image that finished long ago.
    ///
    /// An unset `samples` asks only whether this view has finished as far as it can.
    /// False for a view with no traced layer, since nothing there has converged.
    /// What it does NOT see is post-load work a resource still owes, which changes a texture's contents rather than
    /// its id — `frame::pending_resource_work` and `frame::streaming_resources` are the rest.
    [[nodiscard]] bool is_accumulation_converged(cc::optional<u32> samples = {}) const;

    /// Starts every traced layer of this view over, as a different image would: its mean, and the denoiser's history with it.
    /// For a person asking to see the image converge again, or a change the trace's hash cannot see.
    void restart_accumulation() const;

    [[nodiscard]] view_id id() const;
    [[nodiscard]] view_index index() const { return _view; }

private:
    [[nodiscard]] view_data& target() const;
    [[nodiscard]] layout_ref open_layout(box_style style, grid_params params);

    frame* _frame = nullptr;
    view_index _view = view_index(0);
};

/// A leaf of a layout — one or more views, how they combine, and how the result meets the leaf's rect.
class sv::leaf_ref
{
public:
    leaf_ref(frame* f, layout_node_id node) : _frame(f), _node(node) {}

    /// Adds a view to this leaf.
    /// More than one only makes sense under a post-process that combines them.
    ///
    /// `id` may be formatted (`add_view("pane {}", i)`) and may carry an ImGui-style `##` suffix, which separates two
    /// views sharing a display name.
    [[nodiscard]] view_ref add_view(cc::string_view id);

    template <class Arg0, class... Args>
    [[nodiscard]] view_ref add_view(cc::format_string<std::type_identity_t<Arg0>, std::type_identity_t<Args>...> fmt,
                                    Arg0&& arg0,
                                    Args&&... args)
    {
        return add_view(cc::format(fmt, cc::forward<Arg0>(arg0), cc::forward<Args>(args)...));
    }

    /// Combines this leaf's views into one image.
    void post_process(sv::post_process const& p);

    void fit(fit_mode m);
    void sampler(sampler_mode m);

    /// Whether the key-bound zoom may magnify this leaf.
    void allow_zoom(bool v = true);

    /// Whether a strip above the leaf shows its view's display name; on unless turned off.
    void title(bool v = true);

private:
    [[nodiscard]] layout_leaf& target() const;

    frame* _frame = nullptr;
    layout_node_id _node = layout_node_id(0);
};

/// An open layout container — what `layout_rows()` and friends hand back.
///
/// Children are added through it, so it is the container: there is no "current" one, and nothing has to be closed.
class sv::layout_ref
{
public:
    layout_ref(frame* f, layout_node_id node) : _frame(f), _node(node) {}

    /// Adds a leaf holding one view, and returns that view.
    /// This is the common case — `r.add_view("main").add_scene()` is a whole pane.
    ///
    /// `id` may be formatted and may carry a `##` suffix, exactly as in `leaf_ref::add_view`.
    [[nodiscard]] view_ref add_view(cc::string_view id);

    template <class Arg0, class... Args>
    [[nodiscard]] view_ref add_view(cc::format_string<std::type_identity_t<Arg0>, std::type_identity_t<Args>...> fmt,
                                    Arg0&& arg0,
                                    Args&&... args)
    {
        return add_view(cc::format(fmt, cc::forward<Arg0>(arg0), cc::forward<Args>(args)...));
    }

    /// Adds an empty leaf, for a caller that wants several views in one cell or a post-process over them.
    [[nodiscard]] leaf_ref leaf();

    /// Nests another container inside this one.
    ///
    /// All four are the same container with a different `grid_params`: `rows` pins one column, `columns` one row,
    /// `grid` both counts, and `auto_grid` neither.
    /// The params overload is the one that pins a single dimension — `{.cols = 3}` fills rows of three.
    [[nodiscard]] layout_ref rows(box_style style = {});
    [[nodiscard]] layout_ref columns(box_style style = {});
    [[nodiscard]] layout_ref grid(int cols, int rows, box_style style = {});
    [[nodiscard]] layout_ref grid(grid_params params, box_style style = {});
    [[nodiscard]] layout_ref auto_grid(box_style style = {}, grid_params params = {});

    /// Nests a container placed by fraction of this one, and taken out of its flow.
    /// Siblings tile as if it were absent, and it draws in front — an inset, an overlay, a dragged-out pane.
    [[nodiscard]] layout_ref relative(relative_placement placement, box_style style = {});

    /// This container's margin, border, padding and the spacing between its children.
    void style(box_style const& s);

    [[nodiscard]] layout_node_id node() const { return _node; }

private:
    frame* _frame = nullptr;
    layout_node_id _node = layout_node_id(0);
};

/// Everything a view offers, forwarded to whatever `Derived` calls its default view.
///
/// This is what lets `f.add_scene().add_mesh(m)` mean "the default window's default view's 3D scene" without a caller
/// spelling the chain out — and what keeps that shorthand honest, since it resolves to the very same handle.
template <class Derived>
struct sv::view_api
{
    [[nodiscard]] scene_ref add_scene() { return self().default_view().add_scene(); }
    [[nodiscard]] canvas_ref add_canvas() { return self().default_view().add_canvas(); }

    [[nodiscard]] layout_ref layout_rows(box_style style = {}) { return self().default_view().layout_rows(style); }
    [[nodiscard]] layout_ref layout_columns(box_style style = {})
    {
        return self().default_view().layout_columns(style);
    }
    [[nodiscard]] layout_ref layout_grid(int cols, int rows, box_style style = {})
    {
        return self().default_view().layout_grid(cols, rows, style);
    }
    [[nodiscard]] layout_ref layout_grid(grid_params params, box_style style = {})
    {
        return self().default_view().layout_grid(params, style);
    }
    [[nodiscard]] layout_ref layout_auto_grid(box_style style = {}, grid_params params = {})
    {
        return self().default_view().layout_auto_grid(style, params);
    }

    void camera(sv::camera const& cam) { self().default_view().camera(cam); }
    void initial_camera(sv::camera const& cam) { self().default_view().initial_camera(cam); }
    void initial_orbit(orbit_state const& o) { self().default_view().initial_orbit(o); }
    void reset_orbit(orbit_state const& o) { self().default_view().reset_orbit(o); }
    void initial_fps(fps_state const& pose) { self().default_view().initial_fps(pose); }
    void camera_style(sv::camera_style style) { self().default_view().camera_style(style); }
    void camera_cut() { self().default_view().camera_cut(); }
    void refresh_rate(float rate) { self().default_view().refresh_rate(rate); }

private:
    [[nodiscard]] Derived& self() { return static_cast<Derived&>(*this); }
};

/// Everything a window offers, on top of its default view's surface.
template <class Derived>
struct sv::window_api : view_api<Derived>
{
    /// This window's default view — the one that fills it.
    [[nodiscard]] view_ref view() { return static_cast<Derived&>(*this).default_view(); }
};

/// One window of a frame.
///
/// A window's default view *is* its root view: the texture the window presents.
/// So `f.window().view().layout_rows()` fills the window with a layout, and `f.window().add_scene()` fills it with one
/// 3D scene instead.
class sv::window_ref : public window_api<window_ref>
{
public:
    window_ref(frame* f, u32 window) : _frame(f), _window(window) {}

    /// The root view this window presents.
    [[nodiscard]] view_ref default_view() const;

private:
    frame* _frame = nullptr;
    u32 _window = 0;
};
