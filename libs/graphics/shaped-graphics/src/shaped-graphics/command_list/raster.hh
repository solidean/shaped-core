#pragma once

#include <clean-core/common/utility.hh> // cc::as_bytes
#include <clean-core/container/fixed_vector.hh>
#include <clean-core/container/span.hh>
#include <clean-core/error/optional.hh>
#include <clean-core/string/string_view.hh>
#include <shaped-graphics/binding/binding_group.hh> // sg::declared_binding_group, for bind<G>
#include <shaped-graphics/command_list/array_access_declaration.hh>
#include <shaped-graphics/fwd.hh>
#include <shaped-graphics/resource/index_buffer_view.hh>
#include <shaped-graphics/resource/vertex_buffer_view.hh>
#include <shaped-graphics/resource/views.hh>
#include <typed-geometry/geometry/primitives/aabb.hh>
#include <typed-geometry/linalg/pos.hh>
#include <typed-geometry/linalg/vec.hh>

#include <initializer_list>
#include <type_traits>

/// Raster (graphics-pipeline) recording, reached as `cmd.raster`.
/// A rendering scope binds a set of color / depth-stencil targets, clearing / preserving / discarding each; draws are valid only while one is open.
///
/// The draw API appears three times — on the returned `rendering_scope`, on `cmd.raster`, and on `cmd.raster.manual` — and all three forward to the one command list.
/// It is documented once, on `rendering_scope`.
/// See libs/graphics/shaped-graphics/docs/concepts/command-recording.md.

/// What happens to a target's contents at the start of a rendering scope.
/// Set through the view's .cleared() / .preserved() / .discarded() members, not by hand.
enum class sg::target_op : sg::u8
{
    preserve, ///< keep the existing contents
    clear,    ///< clear to a value before rendering
    discard,  ///< contents become undefined (neither loaded nor cleared)
};

/// A color (render-target) target of a rendering scope: the view plus what to do with it at pass start.
/// Build with view.cleared(color) / view.preserved() / view.discarded().
struct sg::color_target
{
    render_target_view view;
    target_op op = target_op::preserve;
    tg::vec4f clear_color; ///< used only when op == clear
};

/// A depth-stencil target of a rendering scope.
/// Build with view.cleared(depth[, stencil]) / view.preserved() / view.discarded().
struct sg::depth_stencil_target
{
    depth_stencil_view view;
    target_op op = target_op::preserve;
    float clear_depth = 1.0f; ///< used only when op == clear
    u8 clear_stencil = 0;     ///< used only when op == clear
};

/// The region of the target(s) rendering maps to, plus the depth range.
/// Offset/size are in pixels.
/// Omitting the viewport from rendering_info uses the full target extent with depth [0, 1].
struct sg::viewport
{
    tg::pos2f offset; ///< top-left, in pixels
    tg::vec2f size;   ///< width / height, in pixels
    float min_depth = 0.0f;
    float max_depth = 1.0f;
};

/// The targets + rasterizer state a rendering scope binds — passed to cmd.raster.render_to / cmd.raster.manual.begin_rendering.
/// viewport / scissor unset default to the full target extent.
struct sg::rendering_info
{
    cc::fixed_vector<color_target, max_color_targets> color_targets;
    cc::optional<sg::depth_stencil_target> depth_stencil_target;
    cc::optional<sg::viewport> viewport;
    cc::optional<tg::aabb2i> scissor; ///< pixel rect; unset => full target extent

    /// The views each draw renders, view `i` into layer `i` of every target, as its pipeline's `view_count` says.
    /// More than 1 needs every target's view to span exactly that many layers of an array.
    int view_count = 1;

    /// The name of the target set these color targets are, as a generated SGL render target states it; empty for none.
    /// Binding a pipeline built for another set is refused.
    /// The command list copies the name, so it need not outlive the call.
    cc::string_view target_set;
};

/// Parameters of a non-indexed draw: a `{offset = first vertex, size = vertex count}` vertex range,
/// drawn once per instance in the `{offset = first instance, size = instance count}` instance range.
struct sg::draw_config
{
    cc::offset_size vertex_range = {.offset = 0, .size = 0};
    cc::offset_size instance_range = {.offset = 0, .size = 1};
};

/// Parameters of an indexed draw: an `{offset = first index, size = index count}` index range into the bound index buffer,
/// each index offset by `vertex_offset` before the vertex fetch,
/// drawn once per instance in the `{offset = first instance, size = instance count}` instance range.
struct sg::draw_indexed_config
{
    cc::offset_size index_range = {.offset = 0, .size = 0};
    cc::offset_size instance_range = {.offset = 0, .size = 1};
    int vertex_offset = 0; ///< added to each index before the vertex fetch (sub-mesh base vertex)
};

/// One indexed draw's parameters as an indirect draw reads them from a GPU buffer, in the layout every backend shares:
/// D3D12's `D3D12_DRAW_INDEXED_ARGUMENTS`, vulkan's `VkDrawIndexedIndirectCommand`, Metal's and WebGPU's, field for field.
/// A shader that writes them declares a struct of five 4-byte members in this order; a buffer of it re-types with `reinterpret_as`.
/// `first_instance` is where `@instance_index` starts, which is how one draw of many learns which it is.
/// A value other than 0 needs `sg::feature::indirect_first_instance`.
struct sg::draw_indexed_args
{
    u32 index_count = 0;
    u32 instance_count = 1;
    u32 first_index = 0;
    i32 vertex_offset = 0;
    u32 first_instance = 0;
};

/// RAII handle for an open rendering scope, returned by cmd.raster.render_to.
/// Opens the scope on construction (begin_rendering) and closes it at end of scope (end_rendering).
///
/// The raster draw recording lives on this handle: bind a pipeline, set viewport / scissor / inline constants, draw.
/// The same calls are also on `cmd.raster` (both forward to the one command list),
/// but recording through the scope keeps the "draw into this pass" flow on the object that opened it,
/// and lets a routine handed only the scope record without a separate command_list argument.
///
/// Only raster operations are here.
/// Anything else the command list offers — uploads, downloads, the context — is reached through `command_list()`; a rendering scope does not mirror them.
class sg::rendering_scope
{
public:
    ~rendering_scope();

    // Pinned to its command list: neither copyable nor movable (render_to returns it by mandatory copy-elision, so no move is needed).
    rendering_scope(rendering_scope const&) = delete;
    rendering_scope(rendering_scope&&) = delete;
    rendering_scope& operator=(rendering_scope const&) = delete;
    rendering_scope& operator=(rendering_scope&&) = delete;

    // scope queries

    /// The command list this scope records into — for the non-raster operations a scope does not mirror (`command_list().context()`, `command_list().upload`, …).
    /// (`class command_list` disambiguates the type from this accessor of the same name.)
    [[nodiscard]] class command_list& command_list() const { return _cmd; }

    /// Pixel extent the scope's targets share — the size to drive a viewport, scissor or projection with.
    [[nodiscard]] tg::vec2i render_target_size() const { return _size; }

    /// Formats of the bound color targets, in order — usually one.
    /// A routine's pipeline bakes these in, so they are what to build (or key) that pipeline against.
    [[nodiscard]] cc::span<pixel_format const> color_formats() const { return _color_formats; }

    /// Format of the bound depth-stencil target, or empty when the scope has none attached.
    [[nodiscard]] cc::optional<pixel_format> depth_format() const { return _depth_format; }

    // raster draw recording — valid while this scope is alive.
    // Identical to the same calls on cmd.raster; both forward to the owning command list.

    /// Binds `pipeline` as the active raster pipeline for subsequent bind_group / draw calls.
    void bind_pipeline(raster_pipeline const& pipeline);
    /// Binds `group` at slot `group_index` of the active pipeline's layout (must match that slot).
    void bind_group(int group_index, binding_group const& group);

    /// Binds `group` at the index the generated group `G` declares, so no call site writes the number.
    /// The backend still checks that index against the layout the group was built for — this only saves
    /// spelling it.
    template <declared_binding_group G>
    void bind(binding_group const& group)
    {
        bind_group(G::group_index, group);
    }
    /// Binds vertex buffers to consecutive input slots starting at `first_slot` (slot first_slot+i <- views[i]).
    void bind_vertex_buffers(cc::span<vertex_buffer_view const> views, int first_slot = 0);
    void bind_vertex_buffers(std::initializer_list<vertex_buffer_view> views, int first_slot = 0);
    void bind_vertex_buffer(vertex_buffer_view const& view, int slot = 0);
    /// Binds the index buffer read by draw_indexed.
    void bind_index_buffer(index_buffer_view const& view);
    /// Declares per-element access for a *buffer* array / bindless binding, for every draw while the result lives.
    /// It also ends when this rendering scope closes, so declare it after the scope opens and let it die first.
    /// An array the pipeline's code indexes with no live declaration logs and is covered whole, and an empty `elements` declares it unused.
    /// Array element usage cannot be inferred, since a shader may index only some elements, or use them differently.
    /// Each element is tracked at the stages the pipeline's code touches the array in, as a scalar binding is.
    /// `array` is what the shader package generates for the binding, and the by-name overload checks the name as the compute one does.
    [[nodiscard]] array_access_declaration declare_array_buffer_access(buffer_array_binding array,
                                                                       cc::span<array_buffer_access const> elements);
    [[nodiscard]] array_access_declaration declare_array_buffer_access(cc::string_view binding_name,
                                                                       cc::span<array_buffer_access const> elements);
    /// The texture form: each element also names the layout it must be in.
    [[nodiscard]] array_access_declaration declare_array_texture_access(texture_array_binding array,
                                                                        cc::span<array_texture_access const> elements);
    [[nodiscard]] array_access_declaration declare_array_texture_access(cc::string_view binding_name,
                                                                        cc::span<array_texture_access const> elements);
    /// Overrides the rendering scope's viewport / scissor for subsequent draws.
    void set_viewport(viewport const& vp);
    void set_scissor(tg::aabb2i const& rect);
    /// Viewport `i` takes the primitives a vertex stage sends to SGL's `@viewport_index` `i`, clipped by scissor `i`.
    /// More than one needs sg::feature::multi_viewport, and at most `max_viewports`; each one's scissor becomes its own rect.
    void set_viewports(cc::span<viewport const> viewports);
    /// One scissor per viewport `set_viewports` set, as many as it set.
    void set_scissors(cc::span<tg::aabb2i const> rects);
    /// Sets the stencil reference the depth-stencil state's stencil test compares against.
    void set_stencil_reference(u32 reference);
    /// Sets the constant RGBA blend factor that referencing factors use.
    /// It is 0 in every channel until set, and each rendering scope starts at 0 again.
    void set_blend_constants(tg::vec4f constants);
    /// Writes inline constants into the bound pipeline layout's inline_constants block.
    void set_inline_constants(cc::span<byte const> data, cc::optional<isize> offset = {});
    /// POD convenience: bit-copies `value`.
    /// `T` must be trivially copyable, size a multiple of 4 bytes.
    template <class T>
    void set_inline_constants(T const& value, cc::optional<isize> offset = {})
    {
        static_assert(std::is_trivially_copyable_v<T>, "inline-constants payload must be trivially copyable");
        static_assert(sizeof(T) % 4 == 0, "inline-constants payload size must be a multiple of 4 bytes");
        set_inline_constants(cc::as_bytes(cc::span<T const>(&value, 1)), offset);
    }
    /// Records a non-indexed draw of the active pipeline.
    void draw(draw_config const& config = {});
    /// Records an indexed draw of the active pipeline (an index buffer must be bound).
    void draw_indexed(draw_indexed_config const& config = {});
    /// Records a draw of the bound mesh-shaded pipeline: `x * y * z` workgroups of its task stage, or of its mesh stage
    /// where it has none, each of which writes its own vertices and primitives.
    /// Only a pipeline with a mesh stage draws this way, and it draws no other way.
    void draw_mesh_tasks(int x, int y = 1, int z = 1);
    /// Records `count` indexed draws of the active pipeline, whose parameters the GPU reads from `args[first, first + count)` when they run.
    ///
    /// This is how a pass that only the GPU decides — culling — chooses what draws, with no readback: a draw it rejects holds an `instance_count` of 0, which draws nothing.
    /// The count is the caller's; `draw_indexed_indirect_count` reads it from the GPU instead, which spares walking the rejected records.
    /// `args` needs `buffer_usage::indirect_command_buffer`, and a shader writing it needs `readwrite_buffer` too; it must not be bound writable to the same draw.
    /// An index buffer must be bound, and a 16-bit one needs every `first_index` even, which nothing can check on the CPU.
    ///
    /// There is deliberately no non-indexed indirect draw: geometry a vertex shader builds from `@vertex_index` alone draws indexed too.
    /// One small index buffer repeating its pattern serves every copy, the copy being `@vertex_index` divided by its vertex count,
    /// and the index buffer is what lets the GPU shade a vertex shared by several triangles once.
    /// A non-indexed form waits for a use that indexing would not serve.
    void draw_indexed_indirect(buffer<draw_indexed_args> const& args, isize first = 0, isize count = 1);
    /// Records up to `max_count` indexed draws as `draw_indexed_indirect` does, of which the GPU runs as many as `count[count_index]` says, at most `max_count`.
    ///
    /// This is how a culling pass compacts what it keeps: it appends a record per kept draw and counts them, and the rest of `args` is never read.
    /// The records draw in their order in `args`.
    /// It needs `sg::feature::indirect_draw_count`; WebGPU has none, and sg emulates none.
    /// **Metal has no such call and sg lowers it**, encoding the records on the GPU in the same pass, so there `max_count` costs time past 16384, drawn or not.
    /// A static sampler in the pipeline layout makes that a draw per `max_count` record.
    /// The lowering and its cost: libs/graphics/shaped-graphics/docs/concepts/indirect-draws.md
    /// `count` needs `buffer_usage::indirect_command_buffer` as `args` does, and must not be bound writable to the same draw either.
    void draw_indexed_indirect_count(buffer<draw_indexed_args> const& args,
                                     buffer<u32> const& count,
                                     isize max_count,
                                     isize first = 0,
                                     isize count_index = 0);
    /// Records `count` mesh draws of the bound mesh-shaded pipeline, each the workgroup counts the GPU reads from
    /// `args[first, first + count)` when it runs: a culling pass decides how many meshlets draw, with no readback.
    /// A record of a zero count draws nothing; `args` needs `buffer_usage::indirect_command_buffer`, as for
    /// `draw_indexed_indirect`.
    void draw_mesh_tasks_indirect(buffer<dispatch_args> const& args, isize first = 0, isize count = 1);

private:
    friend class command_list_raster_scope;
    rendering_scope(class command_list& cmd, rendering_info const& info); // begins rendering with `info`

    class command_list& _cmd;
    tg::vec2i _size;
    cc::fixed_vector<pixel_format, max_color_targets> _color_formats;
    cc::optional<pixel_format> _depth_format;
};

/// Low-level rendering passthrough, reached as cmd.raster.manual: begin / end a rendering scope by hand, forwarding straight to the backend.
/// begin_rendering and end_rendering must be balanced.
/// Prefer render_to, which pairs them via RAII.
class sg::command_list_raster_manual_scope
{
public:
    void begin_rendering(rendering_info const& info);
    void end_rendering();

    // Draw recording — valid only while a rendering scope is open (begin_rendering / render_to).
    // Identical to `rendering_scope`'s, which documents each call; all forward to the owning command list.

    void bind_pipeline(raster_pipeline const& pipeline);
    void bind_group(int group_index, binding_group const& group);

    /// Binds `group` at the index the generated group `G` declares, so no call site writes the number.
    /// The backend still checks that index against the layout the group was built for — this only saves
    /// spelling it.
    template <declared_binding_group G>
    void bind(binding_group const& group)
    {
        bind_group(G::group_index, group);
    }
    void bind_vertex_buffers(cc::span<vertex_buffer_view const> views, int first_slot = 0);
    void bind_vertex_buffers(std::initializer_list<vertex_buffer_view> views, int first_slot = 0);
    void bind_vertex_buffer(vertex_buffer_view const& view, int slot = 0);
    void bind_index_buffer(index_buffer_view const& view);
    [[nodiscard]] array_access_declaration declare_array_buffer_access(buffer_array_binding array,
                                                                       cc::span<array_buffer_access const> elements);
    [[nodiscard]] array_access_declaration declare_array_buffer_access(cc::string_view binding_name,
                                                                       cc::span<array_buffer_access const> elements);
    [[nodiscard]] array_access_declaration declare_array_texture_access(texture_array_binding array,
                                                                        cc::span<array_texture_access const> elements);
    [[nodiscard]] array_access_declaration declare_array_texture_access(cc::string_view binding_name,
                                                                        cc::span<array_texture_access const> elements);
    void set_viewport(viewport const& vp);
    void set_scissor(tg::aabb2i const& rect);
    void set_viewports(cc::span<viewport const> viewports);
    void set_scissors(cc::span<tg::aabb2i const> rects);
    void set_stencil_reference(u32 reference);
    void set_blend_constants(tg::vec4f constants);
    void set_inline_constants(cc::span<byte const> data, cc::optional<isize> offset = {});
    template <class T>
    void set_inline_constants(T const& value, cc::optional<isize> offset = {})
    {
        static_assert(std::is_trivially_copyable_v<T>, "inline-constants payload must be trivially copyable");
        static_assert(sizeof(T) % 4 == 0, "inline-constants payload size must be a multiple of 4 bytes");
        set_inline_constants(cc::as_bytes(cc::span<T const>(&value, 1)), offset);
    }
    void draw(draw_config const& config = {});
    void draw_indexed(draw_indexed_config const& config = {});
    void draw_mesh_tasks(int x, int y = 1, int z = 1);
    void draw_indexed_indirect(buffer<draw_indexed_args> const& args, isize first = 0, isize count = 1);
    void draw_indexed_indirect_count(buffer<draw_indexed_args> const& args,
                                     buffer<u32> const& count,
                                     isize max_count,
                                     isize first = 0,
                                     isize count_index = 0);
    void draw_mesh_tasks_indirect(buffer<dispatch_args> const& args, isize first = 0, isize count = 1);

    // Pinned to its owning command list: neither copyable nor movable.
    command_list_raster_manual_scope(command_list_raster_manual_scope const&) = delete;
    command_list_raster_manual_scope(command_list_raster_manual_scope&&) = delete;
    command_list_raster_manual_scope& operator=(command_list_raster_manual_scope const&) = delete;
    command_list_raster_manual_scope& operator=(command_list_raster_manual_scope&&) = delete;

private:
    friend class command_list_raster_scope;
    explicit command_list_raster_manual_scope(command_list& cmd) : _cmd(cmd) {}

    command_list& _cmd;
};

/// Raster recording facade for a command list, reached as `cmd.raster`: open a rendering scope over a set of targets, clearing / preserving / discarding each.
/// `manual` exposes the same begin/end by hand.
class sg::command_list_raster_scope
{
public:
    /// Opens a rendering scope over `info`'s targets (applying each target's clear / discard) and returns an RAII handle;
    /// rendering ends when the returned scope is destroyed.
    [[nodiscard]] rendering_scope render_to(rendering_info const& info);

    /// Low-level passthrough: begin / end a rendering scope by hand.
    /// Prefer render_to, which pairs them via RAII.
    command_list_raster_manual_scope manual;

    // Preparing a scope — valid only while no rendering scope is open.
    //
    // A barrier a draw needs is found at the draw, and vulkan and metal cannot hold one inside a scope: they close it,
    // store and reload every target, and open it again.
    // So name before the scope what its draws will touch, after whatever writes it, and the barriers go out as the scope opens.
    // Each infers the access as the draw does, so nothing here says what the access is.
    // A resource named that no draw touches costs a needless barrier, and one left out costs the split it would have spared;
    // neither is wrong, and the draws still declare everything themselves.

    /// What a draw of `pipeline` touches of `group` bound at `group_index`: its footprint's accesses, and each texture's layout.
    /// Array declarations made on `cmd.raster` before the scope apply here too, and they end when that scope closes.
    void prepare_group(raster_pipeline const& pipeline, int group_index, binding_group const& group);
    /// The same at the index the generated group `G` declares.
    template <declared_binding_group G>
    void prepare(raster_pipeline const& pipeline, binding_group const& group)
    {
        prepare_group(pipeline, G::group_index, group);
    }
    /// A buffer an indirect draw reads its records or its count from.
    void prepare_indirect_args(raw_buffer_handle const& args);
    template <class T>
    void prepare_indirect_args(buffer<T> const& args)
    {
        prepare_indirect_args(args.raw());
    }
    /// Buffers the draws fetch vertices or indices from.
    void prepare_vertex_buffers(cc::span<vertex_buffer_view const> views);
    void prepare_vertex_buffers(std::initializer_list<vertex_buffer_view> views);
    void prepare_index_buffer(index_buffer_view const& view);

    // Draw recording — valid only while a rendering scope is open (render_to keeps one alive, or manual.begin_rendering).
    // Identical to `rendering_scope`'s, which documents each call; all forward to the owning command list.

    void bind_pipeline(raster_pipeline const& pipeline);
    void bind_group(int group_index, binding_group const& group);

    /// Binds `group` at the index the generated group `G` declares, so no call site writes the number.
    /// The backend still checks that index against the layout the group was built for — this only saves
    /// spelling it.
    template <declared_binding_group G>
    void bind(binding_group const& group)
    {
        bind_group(G::group_index, group);
    }
    void bind_vertex_buffers(cc::span<vertex_buffer_view const> views, int first_slot = 0);
    void bind_vertex_buffers(std::initializer_list<vertex_buffer_view> views, int first_slot = 0);
    void bind_vertex_buffer(vertex_buffer_view const& view, int slot = 0);
    void bind_index_buffer(index_buffer_view const& view);
    [[nodiscard]] array_access_declaration declare_array_buffer_access(buffer_array_binding array,
                                                                       cc::span<array_buffer_access const> elements);
    [[nodiscard]] array_access_declaration declare_array_buffer_access(cc::string_view binding_name,
                                                                       cc::span<array_buffer_access const> elements);
    [[nodiscard]] array_access_declaration declare_array_texture_access(texture_array_binding array,
                                                                        cc::span<array_texture_access const> elements);
    [[nodiscard]] array_access_declaration declare_array_texture_access(cc::string_view binding_name,
                                                                        cc::span<array_texture_access const> elements);
    void set_viewport(viewport const& vp);
    void set_scissor(tg::aabb2i const& rect);
    void set_viewports(cc::span<viewport const> viewports);
    void set_scissors(cc::span<tg::aabb2i const> rects);
    void set_stencil_reference(u32 reference);
    void set_blend_constants(tg::vec4f constants);
    void set_inline_constants(cc::span<byte const> data, cc::optional<isize> offset = {});
    template <class T>
    void set_inline_constants(T const& value, cc::optional<isize> offset = {})
    {
        static_assert(std::is_trivially_copyable_v<T>, "inline-constants payload must be trivially copyable");
        static_assert(sizeof(T) % 4 == 0, "inline-constants payload size must be a multiple of 4 bytes");
        set_inline_constants(cc::as_bytes(cc::span<T const>(&value, 1)), offset);
    }
    void draw(draw_config const& config = {});
    void draw_indexed(draw_indexed_config const& config = {});
    void draw_mesh_tasks(int x, int y = 1, int z = 1);
    void draw_indexed_indirect(buffer<draw_indexed_args> const& args, isize first = 0, isize count = 1);
    void draw_indexed_indirect_count(buffer<draw_indexed_args> const& args,
                                     buffer<u32> const& count,
                                     isize max_count,
                                     isize first = 0,
                                     isize count_index = 0);
    void draw_mesh_tasks_indirect(buffer<dispatch_args> const& args, isize first = 0, isize count = 1);

    // Pinned to its owning command list: neither copyable nor movable.
    command_list_raster_scope(command_list_raster_scope const&) = delete;
    command_list_raster_scope(command_list_raster_scope&&) = delete;
    command_list_raster_scope& operator=(command_list_raster_scope const&) = delete;
    command_list_raster_scope& operator=(command_list_raster_scope&&) = delete;

private:
    friend class command_list;
    explicit command_list_raster_scope(command_list& cmd) : manual(cmd), _cmd(cmd) {}

    command_list& _cmd;
};
