#include <clean-core/common/assertf.hh>
#include <clean-core/common/utility.hh> // cc::memcpy
#include <shaped-graphics/raytracing/acceleration_structure.hh>
#include <shaped-graphics/raytracing/clusters.hh>
#include <shaped-graphics/raytracing/impl/software_trace.hh>

namespace sg
{
blas::~blas()
{
    if (_software.pool != nullptr)
        _software.pool->release(_software.unit, _software.units);
}

blas::blas(isize size_in_bytes,
           isize build_scratch_size_in_bytes,
           isize update_scratch_size_in_bytes,
           accel_build_flags build_flags,
           int geometry_count)
  : _size_in_bytes(size_in_bytes),
    _build_scratch_size_in_bytes(build_scratch_size_in_bytes),
    _update_scratch_size_in_bytes(update_scratch_size_in_bytes),
    _build_flags(build_flags),
    _geometry_count(geometry_count)
{
}

tlas::~tlas()
{
    if (_software.pool != nullptr)
        _software.pool->release(_software.unit, _software.units);
}

tlas::tlas(isize size_in_bytes,
           isize build_scratch_size_in_bytes,
           isize update_scratch_size_in_bytes,
           accel_build_flags build_flags,
           int instance_count,
           cc::vector<blas_handle> referenced_blases)
  : _size_in_bytes(size_in_bytes),
    _build_scratch_size_in_bytes(build_scratch_size_in_bytes),
    _update_scratch_size_in_bytes(update_scratch_size_in_bytes),
    _build_flags(build_flags),
    _instance_count(instance_count),
    _referenced_blases(cc::move(referenced_blases))
{
}

void impl::set_scope(tlas const& tlas, lifetime_scope scope)
{
    tlas._scope = scope;
}

u64 impl::next_tlas_build()
{
    static auto builds = std::atomic<u64>(0);
    return builds.fetch_add(1, std::memory_order_relaxed) + 1;
}

bool impl::first_take(blas const& blas, u64 build)
{
    return blas._taken_by.exchange(build, std::memory_order_relaxed) != build;
}

void impl::set_build_record(blas const& blas, blas_geometry geometry, int hit_record_stride)
{
    // Only ever called on a structure nobody else holds yet, and never on one created const.
    auto& b = const_cast<sg::blas&>(blas);
    b._geometry = geometry;
    b._hit_record_stride = hit_record_stride;
}

impl::geometry_layout impl::layout_of(blas_triangles const& geometry)
{
    return {.count = geometry.vertex_count,
            .stride_in_bytes = geometry.vertex_stride_in_bytes,
            .index_count = geometry.indices != nullptr ? geometry.index_count : 0,
            .index_type = geometry.indices != nullptr ? geometry.index_type : index_format::uint32,
            .micromap = geometry.micromap.get(),
            .micromap_index_type = geometry.micromap != nullptr ? geometry.micromap_index_type : index_format::uint32,
            .pose_count = geometry.later_poses.size(),
            .is_indexed = geometry.indices != nullptr,
            .has_transform = geometry.transform != nullptr,
            .is_opaque = geometry.is_opaque};
}

impl::geometry_layout impl::layout_of(blas_aabbs const& geometry)
{
    return {.count = geometry.aabb_count,
            .stride_in_bytes = geometry.aabb_stride_in_bytes,
            .is_opaque = geometry.is_opaque};
}

void impl::set_layouts(blas const& blas, cc::vector<geometry_layout> layouts)
{
    // Only ever called on a structure nobody else holds yet, and never on one created const.
    const_cast<sg::blas&>(blas)._layouts = cc::move(layouts);
}

cc::span<impl::geometry_layout const> impl::layouts_of(blas const& blas)
{
    return blas._layouts;
}

void impl::count_refit(blas const& blas)
{
    blas._refits.fetch_add(1, std::memory_order_relaxed);
}

u64 impl::refits_of(blas const& blas)
{
    return blas._refits.load(std::memory_order_relaxed);
}

void impl::set_updatable_blases(tlas const& tlas, cc::vector<updatable_blas> blases)
{
    // Only ever called on a structure nobody else holds yet, and never on one created const.
    const_cast<sg::tlas&>(tlas)._updatable = cc::move(blases);
}

cc::span<impl::updatable_blas const> impl::updatable_blases_of(tlas const& tlas)
{
    return tlas._updatable;
}

void impl::check_current([[maybe_unused]] tlas const& tlas, [[maybe_unused]] cc::string_view what)
{
#if CC_ASSERT_ENABLED
    for (auto const& u : updatable_blases_of(tlas))
        if (auto const blas = u.blas.lock())
            CC_ASSERTF(refits_of(*blas) == u.refits,
                       "{}: a tlas is traced over a BLAS refit since the tlas was built, so the trace would see it "
                       "only "
                       "in part; build the tlas again after the refit",
                       what);
#endif
}

void impl::set_micromaps(blas const& blas, cc::vector<micromap_handle> micromaps)
{
    // Only ever called on a structure nobody else holds yet, and never on one created const.
    const_cast<sg::blas&>(blas)._micromaps = cc::move(micromaps);
}

void impl::set_compacted_size(blas const& blas, bytes_future sizes, isize index)
{
    // Only ever called on a structure nobody else holds yet, and never on one created const.
    auto& to = const_cast<sg::blas&>(blas);
    to._compacted_sizes = cc::move(sizes);
    to._compacted_size_index = index;
}

void impl::copy_build_records(blas const& source, blas const& copy)
{
    // Only ever called on a structure nobody else holds yet, and never on one created const.
    auto& to = const_cast<sg::blas&>(copy);
    to._geometry = source._geometry;
    to._hit_record_stride = source._hit_record_stride;
    to._micromaps = source._micromaps;
    to._layouts = source._layouts;
}

cc::optional<isize> blas::compacted_size_in_bytes() const
{
    auto const bytes = _compacted_sizes.try_get_bytes();
    auto const offset = _compacted_size_index * isize(sizeof(u64));
    if (!bytes.has_value() || bytes.value().size() < offset + isize(sizeof(u64)))
        return {};
    auto size = u64(0);
    cc::memcpy(&size, bytes.value().data() + offset, sizeof(u64));
    return isize(size);
}

void impl::set_software_region(blas const& blas, software_region region)
{
    // Only ever called on a structure nobody else holds yet, and never on one created const.
    const_cast<sg::blas&>(blas)._software = region;
}

void impl::set_software_region(tlas const& tlas, software_region region)
{
    const_cast<sg::tlas&>(tlas)._software = region;
}

impl::software_region const& impl::software_region_of(blas const& blas)
{
    return blas._software;
}

impl::software_region const& impl::software_region_of(tlas const& tlas)
{
    return tlas._software;
}

micromap::~micromap() = default;

micromap::micromap(isize size_in_bytes, isize build_scratch_size_in_bytes, cc::vector<micromap_usage> usage)
  : _size_in_bytes(size_in_bytes), _build_scratch_size_in_bytes(build_scratch_size_in_bytes), _usage(cc::move(usage))
{
}

isize micromap::map_count() const
{
    auto count = isize(0);
    for (auto const& u : _usage)
        count += isize(u.count);
    return count;
}

void impl::set_instance_records(tlas const& tlas, cc::vector<tlas_instance_record> records)
{
    // A set is immutable, so only a pool can be rebuilt under a structure; a scene reaches a few at most.
    auto pools = cc::vector<reached_pool>();
    for (auto const& r : records)
    {
        if (r.blas == nullptr || dynamic_cast<cluster_pool const*>(r.blas->_clusters.get()) == nullptr)
            continue;
        auto known = false;
        for (auto const& p : pools)
            known = known || p.pool == r.blas->_clusters;
        if (!known)
            pools.push_back({.pool = r.blas->_clusters, .generation = r.blas->_cluster_generation});
    }
    tlas._reached_pools.lock([&](cc::vector<reached_pool>& current) { current = cc::move(pools); });

    auto snapshot = std::make_shared<cc::vector<tlas_instance_record> const>(cc::move(records));
    tlas._instance_records.lock([&](std::shared_ptr<cc::vector<tlas_instance_record> const>& current)
                                { current = cc::move(snapshot); });
}

void impl::set_clusters(blas const& blas, cluster_set_handle clusters)
{
    auto& b = const_cast<sg::blas&>(blas);
    b._cluster_generation = clusters != nullptr ? clusters->generation() : 0;
    b._clusters = cc::move(clusters);
}

bool blas::is_stale() const
{
    return _clusters != nullptr && _clusters->generation() != _cluster_generation;
}

u64 impl::bump_generation(cluster_pool const& pool)
{
    return pool._generation.fetch_add(1, std::memory_order_acq_rel) + 1;
}

void impl::clear_instance_records(tlas const& tlas)
{
    tlas._instance_records.lock([](std::shared_ptr<cc::vector<tlas_instance_record> const>& current)
                                { current = nullptr; });
    tlas._reached_pools.lock([](cc::vector<reached_pool>& current) { current.clear(); });
}

bool impl::reaches_rebuilt_pool(tlas const& tlas)
{
    return tlas._reached_pools.lock(
        [](cc::vector<reached_pool> const& pools)
        {
            for (auto const& p : pools)
                if (p.pool->generation() != p.generation)
                    return true;
            return false;
        });
}

std::shared_ptr<cc::vector<impl::tlas_instance_record> const> impl::instance_records_of(tlas const& tlas)
{
    return tlas._instance_records.lock([](std::shared_ptr<cc::vector<tlas_instance_record> const> const& current)
                                       { return current; });
}
} // namespace sg
