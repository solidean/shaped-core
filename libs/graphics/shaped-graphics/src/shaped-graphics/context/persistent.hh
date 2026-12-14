#pragma once

#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/error/result.hh>
#include <shaped-graphics/binding/binding_group.hh> // sg::declared_binding_set, sg::slotted_view
#include <shaped-graphics/context/upload.hh>        // sg::upload_range, what the create_buffer_from_* factories take
#include <shaped-graphics/fwd.hh>
#include <shaped-graphics/memory/allocation_info.hh>
#include <shaped-graphics/resource/buffer.hh>               // typed buffer<T> wrapper (returned by create_buffer below)
#include <shaped-graphics/resource/rebar_buffer.hh>         // returned by create_rebar_buffer below
#include <shaped-graphics/resource/texture_descriptions.hh> // shape-specific descriptions + the typed factories below
#include <shaped-graphics/types.hh>

/// Resource factory for a context's *persistent* lifetime scope, reached as `ctx.persistent`.
/// Persistent resources live until their handles are released, unlike ctx.transient's, which the backend recycles per epoch.
/// See lifetime_scope.
///
/// One spelling per create, and it throws: running out of memory is not something a call site can act on, so there is
/// no fallible twin to choose between — see docs/error-handling.md.
/// Best-effort rather than a contract: a backend whose creation is asynchronous reports on ctx.take_pending_errors().
/// The throwing flavor raises sg::allocation_exception or sg::binding_group_exception, and sg::device_lost_exception if the device was lost.
/// Contract violations assert in either flavor — they are bugs, not runtime failures.
class sg::context_persistent_scope
{
    // buffers
public:
    /// Allocates a GPU-resident buffer; size must be >= 0, and 0 is a valid empty buffer with no allocation.
    /// `alloc` selects the backing memory (see allocation_info) and must name the persistent scope.
    /// Throws sg::allocation_exception on allocation failure.
    [[nodiscard]] raw_buffer_handle create_raw_buffer(isize size_in_bytes,
                                                      buffer_usages usage,
                                                      allocation_info const& alloc = {});

    // Typed buffer factory — allocates `element_count` elements of `T`, so element_count * sizeof(T) bytes.
    // Returns the wrapped `buffer<T>`, whose view factories are typed by `T`.
    // `element_count` must be >= 0, and 0 is a valid empty buffer.
    // Error behaviour mirrors create_raw_buffer.

    template <class T>
    [[nodiscard]] buffer<T> create_buffer(isize element_count, buffer_usages usage, allocation_info const& alloc = {})
    {
        return buffer<T>::from_raw(create_raw_buffer(element_count * isize(sizeof(T)), usage, alloc));
    }

    // Filled buffer factories — the preferred way to create a buffer with contents.
    // Each allocates a buffer sized exactly to its data and streams the data in through ctx.upload, so no command list is involved.
    // `usage` gains buffer_usage::copy_dst, which the upload needs.
    // A later command list that reads the buffer waits for the copy on its own.
    // The data is pinned with cc::make_pinned_data: a pinned_data or an owning rvalue is uploaded in place, anything else is copied once.
    // Empty data is a valid empty buffer.
    // Error behaviour mirrors create_raw_buffer.

    /// A buffer holding `bytes`, returned raw — the byte-level form, as bytes_to_buffer is on ctx.upload.
    template <upload_byte_range Bytes>
    [[nodiscard]] raw_buffer_handle create_buffer_from_bytes(Bytes&& bytes,
                                                             buffer_usages usage,
                                                             allocation_info const& alloc = {})
    {
        return create_raw_buffer_from_pin(impl::pin_upload_range(cc::forward<Bytes>(bytes)), usage, alloc);
    }

    /// A `buffer<T>` holding every element of `data`, `T` being the range's element type.
    template <upload_range Data>
    [[nodiscard]] buffer<std::ranges::range_value_t<Data>> create_buffer_from_data(Data&& data,
                                                                                   buffer_usages usage,
                                                                                   allocation_info const& alloc = {})
    {
        auto const pin = impl::pin_upload_range(cc::forward<Data>(data));
        return buffer<std::ranges::range_value_t<Data>>::from_raw(
            create_raw_buffer_from_pin(pin.as_bytes(), usage, alloc));
    }

    /// A one-element `buffer<T>` holding `value`.
    template <class T>
    [[nodiscard]] buffer<T> create_buffer_from_pod(T const& value, buffer_usages usage, allocation_info const& alloc = {})
    {
        return create_buffer_from_data(cc::span<T const>(&value, 1), usage, alloc);
    }

    /// A buffer of `element_count` elements of `T` in device memory the CPU writes through a mapping (see rebar_buffer.hh).
    /// Requires `sg::feature::rebar`; `element_count` must be >= 0, and 0 is a valid empty buffer.
    /// Dedicated always, since it takes no allocation_info, and its contents start undefined.
    /// Throws sg::allocation_exception on allocation failure, running out of CPU-visible device memory included.
    template <class T>
    [[nodiscard]] rebar_buffer<T> create_rebar_buffer(isize element_count, buffer_usages usage)
    {
        auto allocation = create_rebar_allocation(element_count * isize(sizeof(T)), usage);
        return rebar_buffer<T>(buffer<T>::from_raw(cc::move(allocation.buffer)), allocation.mapped);
    }

    // textures
public:
    /// Allocates a GPU-resident texture from a description; `alloc` selects the backing memory, dedicated by default.
    /// Returns the raw handle — wrap it in a `texture<Traits>` for shape-checked access.
    /// Throws sg::allocation_exception on allocation failure.
    [[nodiscard]] raw_texture_handle create_raw_texture(texture_description const& desc,
                                                        allocation_info const& alloc = {});

    // Typed texture factories — take a shape-specific description (see texture_descriptions.hh), expand it to a full texture_description, and return the wrapped `texture<Traits>`.
    // `create_texture` / `try_create_texture` are the generic core, deducing the shape from the description.
    // The named `create_texture_2d` / … wrappers exist so the description can be brace-initialized at the call site: `create_texture_2d({.width = 256, ...})`.
    // The deduced `create_texture` template cannot do that.
    // Error behaviour mirrors create_raw_texture.

    template <class Desc>
    [[nodiscard]] typename Desc::texture_type create_texture(Desc const& desc, allocation_info const& alloc = {})
    {
        return Desc::texture_type::from_raw(create_raw_texture(desc.to_texture_description(), alloc));
    }

    [[nodiscard]] texture_1d create_texture_1d(texture_1d_description const& d, allocation_info const& alloc = {})
    {
        return create_texture(d, alloc);
    }

    [[nodiscard]] texture_2d create_texture_2d(texture_2d_description const& d, allocation_info const& alloc = {})
    {
        return create_texture(d, alloc);
    }

    [[nodiscard]] texture_3d create_texture_3d(texture_3d_description const& d, allocation_info const& alloc = {})
    {
        return create_texture(d, alloc);
    }

    [[nodiscard]] texture_cube create_texture_cube(texture_cube_description const& d, allocation_info const& alloc = {})
    {
        return create_texture(d, alloc);
    }

    [[nodiscard]] texture_1d_array create_texture_1d_array(texture_1d_array_description const& d,
                                                           allocation_info const& alloc = {})
    {
        return create_texture(d, alloc);
    }

    [[nodiscard]] texture_2d_array create_texture_2d_array(texture_2d_array_description const& d,
                                                           allocation_info const& alloc = {})
    {
        return create_texture(d, alloc);
    }

    [[nodiscard]] texture_cube_array create_texture_cube_array(texture_cube_array_description const& d,
                                                               allocation_info const& alloc = {})
    {
        return create_texture(d, alloc);
    }

    [[nodiscard]] texture_2d_ms create_texture_2d_ms(texture_2d_ms_description const& d,
                                                     allocation_info const& alloc = {})
    {
        return create_texture(d, alloc);
    }

    [[nodiscard]] texture_2d_array_ms create_texture_2d_array_ms(texture_2d_array_ms_description const& d,
                                                                 allocation_info const& alloc = {})
    {
        return create_texture(d, alloc);
    }

    [[nodiscard]] texture_cube_ms create_texture_cube_ms(texture_cube_ms_description const& d,
                                                         allocation_info const& alloc = {})
    {
        return create_texture(d, alloc);
    }

    [[nodiscard]] texture_cube_array_ms create_texture_cube_array_ms(texture_cube_array_ms_description const& d,
                                                                     allocation_info const& alloc = {})
    {
        return create_texture(d, alloc);
    }

    // memory heaps
public:
    /// Allocates a GPU memory heap of `size_in_bytes` that placed resources sub-allocate into.
    /// Query a resource's requirements from the heap, pick an offset, then create_* with that placement.
    /// Size must be >= 0, and 0 is a valid empty heap; throws sg::allocation_exception on allocation failure.
    /// A heap holds one kind of resource, buffers unless `contents` says textures, which not every backend places.
    [[nodiscard]] memory_heap_handle create_memory_heap(isize size_in_bytes,
                                                        memory_heap_contents contents = memory_heap_contents::buffers);

    // acceleration structures
public:
    /// Allocates an empty partitioned_tlas for `desc`'s capacities, which `cmd.raytracing.update` then fills.
    /// Unlike build_tlas this records nothing: the size follows from the capacities alone.
    /// Requires `sg::feature::partitioned_tlas`; throws sg::allocation_exception on allocation failure.
    [[nodiscard]] partitioned_tlas_handle create_partitioned_tlas(partitioned_tlas_description const& desc);

    /// A table of `blases` a shader copies addresses from into GPU-written records, holding each of them.
    /// Each must be built and unexpired, and the list non-empty; the addresses are uploaded once, here.
    /// Requires `sg::feature::partitioned_tlas` or `gpu_written_tlas`; throws sg::allocation_exception on allocation failure.
    [[nodiscard]] blas_table_handle create_blas_table(cc::span<blas_handle const> blases);

    /// `capacity` empty slots of BLASes a shader copies addresses from, each assigned, replaced and released on its own.
    /// Requires `sg::feature::partitioned_tlas` or `gpu_written_tlas`; `ctx` must outlive them.
    [[nodiscard]] blas_slots_handle create_blas_slots(isize capacity);

    /// A table of `buffers` a shader copies addresses from into GPU-written cluster records, holding each of them.
    /// Each must carry `buffer_usage::accel_structure_build_input`, and the list be non-empty.
    /// Requires `sg::feature::clustered_geometry`; throws sg::allocation_exception on allocation failure.
    [[nodiscard]] buffer_table_handle create_buffer_table(cc::span<raw_buffer_handle const> buffers);

    /// An empty cluster pool for `desc`'s capacities, which `cmd.raytracing.build_clusters_indirect` fills in place.
    /// Requires `sg::feature::clustered_geometry`; throws sg::allocation_exception on allocation failure.
    [[nodiscard]] cluster_pool_handle create_cluster_pool(cluster_pool_description const& desc);

    // bind path
    // binding_group_layout / pipeline_layout / compute_pipeline creation is not here — those are schemas / PSOs, not lifetime-scoped GPU resources.
    // They live on the raw `ctx.uncached` scope; prefer `ctx.cached`.
public:
    /// Instantiates `layout` with the given name→view bindings, validating each against the layout.
    /// Throws sg::binding_group_exception on a wiring error (unknown/missing binding, kind mismatch) or descriptor-heap exhaustion.
    [[nodiscard]] binding_group_handle create_binding_group(binding_group_layout_handle layout,
                                                            cc::span<named_view const> views,
                                                            cc::span<named_sampler const> samplers = {});

    /// The same, keyed by layout slot rather than by binding name — see sg::slotted_view.
    [[nodiscard]] binding_group_handle create_binding_group(binding_group_layout_handle layout,
                                                            cc::span<slotted_view const> views,
                                                            cc::span<named_sampler const> samplers = {});

    /// Builds a group from the generated group struct `G`, against a layout the caller already holds.
    ///
    /// Which scope you call is the lifetime: a group rebuilt every frame belongs on `ctx.transient`, one that
    /// outlives an epoch on `ctx.persistent`.
    ///
    /// **The layout is passed in rather than acquired here**, because a group is created on the frame path —
    /// once per texture switch in an imgui pass — and acquiring hashes the declared table and takes the
    /// pipeline cache's lock to look it up.
    /// Acquire it once, in init, with `ctx.cached.acquire_binding_group_layout<G>()`.
    ///
    /// A sampler `G` gathered that `layout` already declares static is dropped rather than passed on: dx12
    /// refuses a static sampler supplied per group, so sending it would be an error rather than a duplicate.
    /// That is what lets the runtime-samplers overload of `acquire_binding_group_layout<G>` pair with this.
    ///
    /// Throws sg::binding_group_exception on a layout that does not match `G`, and sg::device_lost_exception
    /// on a lost device.
    template <declared_binding_set G>
    [[nodiscard]] binding_group_handle create_binding_group(binding_group_layout_handle const& layout, G const& group)
    {
        cc::vector<slotted_view> views;
        cc::vector<named_sampler> samplers;
        group.gather(views, samplers);
        if constexpr (impl::has_implicit_constants<G>)
        {
            auto block = cc::vector<byte>::create_filled(G::constants_size, byte(0));
            group.write_constants(block);
            views.push_back({.slot = binding_slot(G::constants_slot), .view = implicit_constants(cc::move(block))});
        }
        impl::drop_static_samplers(*layout, samplers);
        return create_binding_group(layout, views, samplers);
    }

    /// Opens a staging_binding_group over `layout`: a mutable descriptor image that `set` updates one slot at a time and `snapshot` mints binding_groups from.
    /// It starts fully vacant, so every scalar view binding must be set before the first snapshot.
    /// Throws sg::binding_group_exception if the staging descriptors cannot be allocated.
    ///
    /// A layout with an unbounded binding needs `unbounded_capacity`, at least 1: the elements that binding holds in this group, all of them vacant until set.
    /// Every snapshot is a group of that size, so a bindless table picks its capacity once, as it would a fixed array's.
    /// A layout without one takes 0.
    [[nodiscard]] staging_binding_group_handle create_staging_binding_group(binding_group_layout_handle layout,
                                                                            int unbounded_capacity = 0);

    // Pinned to its owning context: neither copyable nor movable.
    context_persistent_scope(context_persistent_scope const&) = delete;
    context_persistent_scope(context_persistent_scope&&) = delete;
    context_persistent_scope& operator=(context_persistent_scope const&) = delete;
    context_persistent_scope& operator=(context_persistent_scope&&) = delete;

private:
    // The fallible cores the throwing creates above are built on.
    //
    // Not public: an exhaustion failure is not something a caller can act on, and offering the choice
    // implied that it was — see docs/error-handling.md.

    [[nodiscard]] cc::result<raw_buffer_handle> try_create_raw_buffer(isize size_in_bytes,
                                                                      buffer_usages usage,
                                                                      allocation_info const& alloc = {});

    [[nodiscard]] cc::result<raw_texture_handle> try_create_raw_texture(texture_description const& desc,
                                                                        allocation_info const& alloc = {});

    [[nodiscard]] cc::result<memory_heap_handle> try_create_memory_heap(isize size_in_bytes,
                                                                        memory_heap_contents contents);

    // The one core the create_buffer_from_* factories share: a copy_dst buffer of bytes.size(), filled through ctx.upload.
    [[nodiscard]] raw_buffer_handle create_raw_buffer_from_pin(cc::pinned_data<byte const> bytes,
                                                               buffer_usages usage,
                                                               allocation_info const& alloc);

    // The untyped core create_rebar_buffer wraps.
    [[nodiscard]] rebar_allocation create_rebar_allocation(isize size_in_bytes, buffer_usages usage);

    [[nodiscard]] cc::result<binding_group_handle> try_create_binding_group(binding_group_layout_handle layout,
                                                                            cc::span<named_view const> views,
                                                                            cc::span<named_sampler const> samplers = {});

    [[nodiscard]] cc::result<binding_group_handle> try_create_binding_group(binding_group_layout_handle layout,
                                                                            cc::span<slotted_view const> views,
                                                                            cc::span<named_sampler const> samplers = {});

    [[nodiscard]] cc::result<staging_binding_group_handle> try_create_staging_binding_group(binding_group_layout_handle layout,
                                                                                            int unbounded_capacity);

    /// A generated group's constant block, in a persistent buffer the group keeps alive through its view.
    /// Filled through `ctx.upload`, which a later command list reading it waits for.
    [[nodiscard]] raw_view implicit_constants(cc::vector<byte> block);

    // Only a context constructs its own scope; the scope in turn reaches the context's protected backend virtuals (mutual friendship).
    friend class context;
    explicit context_persistent_scope(context& ctx) : _ctx(ctx) {}

    context& _ctx;
};
