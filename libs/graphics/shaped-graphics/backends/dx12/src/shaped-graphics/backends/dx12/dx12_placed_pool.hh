#pragma once

#include <clean-core/container/map.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/thread/mutex.hh>
#include <shaped-graphics/backends/dx12/dx12_common.hh>
#include <shaped-graphics/fwd.hh>

namespace sg::backend::dx12
{
class dx12_placed_pool;
} // namespace sg::backend::dx12

/// Placed transient resources whose GPU work has finished, kept for a later create to take again instead of making one.
/// A transient scope that asks in the same order each epoch lands on the same heap, offset and description,
/// so its resources are created once and wrapped anew each epoch.
/// A taken resource is in whatever state its last use left it, which is sound only because a placed resource
/// starts tracked as undefined: its first barrier discards, from any layout.
/// One kept longer than `max_idle_epochs` without being taken is released, as is everything once the context shuts down.
/// Thread-safe: creates take on any thread, and the epoch sweep gives back on whichever thread retires.
class sg::backend::dx12::dx12_placed_pool
{
public:
    /// Where and what a resource is, and the state it was created in: a take must match each field.
    struct key
    {
        ID3D12Heap* heap = nullptr;
        u64 offset = 0;
        D3D12_RESOURCE_DESC desc = {};
        /// What it was created in: acceleration-structure storage stays in its state for life,
        /// and without the Agility SDK nothing in its description tells it from a plain buffer of the same size.
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    };

    static constexpr u64 max_idle_epochs = 8;

    /// A kept resource matching `k`, or null where there is none.
    [[nodiscard]] ComPtr<ID3D12Resource> take(key const& k);

    /// Keeps `resource`, placed as `k` in `heap`, which it holds alive while kept.
    void give(key const& k, ComPtr<ID3D12Resource> resource, sg::memory_heap_handle heap);

    /// Opens `epoch`, and releases what was given back more than `max_idle_epochs` before it.
    void release_idle(u64 epoch);

    void clear();

    /// How many are kept now.
    [[nodiscard]] isize size() const;

    /// How many takes found one, over the pool's life.
    [[nodiscard]] isize taken() const;

private:
    struct kept
    {
        key k;
        ComPtr<ID3D12Resource> resource;
        sg::memory_heap_handle heap;
        u64 epoch = 0;
    };

    struct state
    {
        // by the hash of a key; a list, since equal keys may come back from epochs in flight together
        cc::map<u64, cc::vector<kept>> by_key;
        isize count = 0;
        isize taken = 0;
        u64 epoch = 0; // the newest release_idle's, which stamps what is given back
    };

    mutable cc::mutex<state> _state;
};
