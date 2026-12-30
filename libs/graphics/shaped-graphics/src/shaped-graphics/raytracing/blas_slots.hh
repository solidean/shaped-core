#pragma once

#include <clean-core/container/vector.hh>
#include <shaped-graphics/fwd.hh>
#include <shaped-graphics/raytracing/blas_table.hh>
#include <shaped-graphics/resource/buffer.hh>
#include <shaped-graphics/resource/views.hh>

/// BLASes in numbered slots a shader names them by, each assigned, replaced and released on its own: a blas_table that changes.
/// A slot keeps its number for as long as it is assigned, so a record written once may name it for many frames.
///
/// Every write of an address is recorded on the command list given, so the lists before it read the slot's old address
/// and the lists after it the new one; the lists reading a slot must run on the queue that list runs on.
/// A released slot reads as no BLAS from that list on, and is handed out again only once the GPU completed the epoch it
/// was released in, so a list still in flight never reads a newcomer's address in its place.
/// A BLAS replaced or released is held until that epoch completed too.
///
/// `table()` is the slots as a `blas_table`, which every build and update taking tables takes:
/// it holds the BLASes assigned when it was taken, so a TLAS built from it holds every BLAS it may name however the slots change later.
/// Created through `ctx.persistent.create_blas_slots`; `ctx` must outlive it.
/// Not thread-safe: one thread owns it, and that thread records the lists its writes go to.
class sg::blas_slots
{
public:
    blas_slots(context& ctx, isize capacity);

    /// A free slot holding `blas`, which must be non-null and not expired; the slots grow by doubling where none is free.
    [[nodiscard]] u32 assign(command_list& cmd, blas_handle blas);

    /// `slot`, which must be assigned, holds `blas` from `cmd` on, as a compacted copy takes its source's place.
    void replace(command_list& cmd, u32 slot, blas_handle blas);

    /// `slot`, which must be assigned, holds nothing from `cmd` on; it is handed out again once the GPU completed this epoch.
    void release(command_list& cmd, u32 slot);

    /// What `slot` holds, null where it is free.
    [[nodiscard]] blas_handle const& at(u32 slot) const { return _occupants[slot]; }

    /// The slots as a table, holding the BLASes assigned now; taken again only once a slot changed.
    [[nodiscard]] blas_table_handle const& table();

    /// The addresses, a slot each, for a binding of `buffer[accel.blas_ref]`; a free slot's is zero, `accel.no_blas()`.
    [[nodiscard]] readonly_buffer_view<gpu_blas_ref> view() const { return _addresses.as_readonly_buffer(); }

    [[nodiscard]] isize capacity() const { return _occupants.size(); }

    /// How many slots are assigned.
    [[nodiscard]] isize size() const { return _assigned; }

    blas_slots(blas_slots const&) = delete;
    blas_slots& operator=(blas_slots const&) = delete;

private:
    /// A slot released, or a BLAS replaced, waiting for the GPU to complete the epoch it happened in.
    struct retired
    {
        u32 slot = ~0u; // ~0u for a replaced BLAS, whose slot stays assigned
        epoch at = {};
        blas_handle blas;
    };

    /// Frees what the GPU is done with.
    void reclaim();
    /// Doubles the slots, none being free, the new buffer written whole by the next write.
    void grow();
    /// Records `slot`'s address on `cmd`, or every slot's after a growth.
    void write(command_list& cmd, u32 slot);

    context& _ctx;
    buffer<gpu_blas_ref> _addresses;
    /// the addresses as the host last wrote them, which a grown buffer is filled from
    cc::vector<gpu_blas_ref> _written;
    cc::vector<blas_handle> _occupants;
    /// free slots, the lowest last, so it is handed out first
    cc::vector<u32> _free;
    cc::vector<retired> _retired;
    blas_table_handle _table;
    isize _assigned = 0;
    bool _whole_unwritten = true;
};
