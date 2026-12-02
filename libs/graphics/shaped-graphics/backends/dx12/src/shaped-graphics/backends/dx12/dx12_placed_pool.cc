#include <clean-core/common/hash.hh>
#include <shaped-graphics/backends/dx12/dx12_placed_pool.hh>
#include <shaped-graphics/memory/memory_heap.hh>

namespace sg::backend::dx12
{
namespace
{
// field by field: the description has padding, which neither a hash nor a comparison of its bytes may read
[[nodiscard]] u64 hash_of(dx12_placed_pool::key const& k)
{
    auto const& d = k.desc;
    return cc::make_hash_finalized(u64(reinterpret_cast<uintptr_t>(k.heap)), k.offset, u32(d.Dimension),
                                   u64(d.Alignment), u64(d.Width), u32(d.Height), u32(d.DepthOrArraySize),
                                   u32(d.MipLevels), u32(d.Format), u32(d.SampleDesc.Count), u32(d.SampleDesc.Quality),
                                   u32(d.Layout), u32(d.Flags), u32(k.state));
}

[[nodiscard]] bool same(dx12_placed_pool::key const& a, dx12_placed_pool::key const& b)
{
    auto const& x = a.desc;
    auto const& y = b.desc;
    return a.heap == b.heap && a.offset == b.offset && x.Dimension == y.Dimension && x.Alignment == y.Alignment
        && x.Width == y.Width && x.Height == y.Height && x.DepthOrArraySize == y.DepthOrArraySize
        && x.MipLevels == y.MipLevels && x.Format == y.Format && x.SampleDesc.Count == y.SampleDesc.Count
        && x.SampleDesc.Quality == y.SampleDesc.Quality && x.Layout == y.Layout && x.Flags == y.Flags
        && a.state == b.state;
}
} // namespace

ComPtr<ID3D12Resource> dx12_placed_pool::take(key const& k)
{
    auto const h = hash_of(k);
    return _state.lock(
        [&](state& s) -> ComPtr<ID3D12Resource>
        {
            auto* const list = s.by_key.get_ptr(h);
            if (list == nullptr)
                return nullptr;
            for (auto i = list->size() - 1; i >= 0; --i)
                if (same((*list)[i].k, k))
                {
                    auto resource = cc::move((*list)[i].resource);
                    list->remove_at_unordered(i);
                    --s.count;
                    ++s.taken;
                    return resource;
                }
            return nullptr;
        });
}

void dx12_placed_pool::give(key const& k, ComPtr<ID3D12Resource> resource, sg::memory_heap_handle heap)
{
    auto const h = hash_of(k);
    _state.lock(
        [&](state& s)
        {
            s.by_key[h].push_back({.k = k, .resource = cc::move(resource), .heap = cc::move(heap), .epoch = s.epoch});
            ++s.count;
        });
}

void dx12_placed_pool::release_idle(u64 epoch)
{
    // released outside the lock, which a resource's release never needs
    auto released = cc::vector<kept>();
    _state.lock(
        [&](state& s)
        {
            s.epoch = epoch;
            if (s.count == 0 || epoch <= max_idle_epochs)
                return;
            auto const oldest = epoch - max_idle_epochs;
            auto emptied = cc::vector<u64>();
            for (auto [h, list] : s.by_key)
            {
                for (auto i = list.size() - 1; i >= 0; --i)
                    if (list[i].epoch < oldest)
                    {
                        released.push_back(cc::move(list[i]));
                        list.remove_at_unordered(i);
                        --s.count;
                    }
                if (list.empty())
                    emptied.push_back(h);
            }
            for (auto const h : emptied)
                s.by_key.erase(h);
        });
}

void dx12_placed_pool::clear()
{
    auto released = _state.lock(
        [](state& s)
        {
            s.count = 0;
            return cc::move(s.by_key);
        });
}

isize dx12_placed_pool::size() const
{
    return _state.lock([](state const& s) { return s.count; });
}

isize dx12_placed_pool::taken() const
{
    return _state.lock([](state const& s) { return s.taken; });
}
} // namespace sg::backend::dx12
