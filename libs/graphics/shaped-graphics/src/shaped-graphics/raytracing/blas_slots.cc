#include "blas_slots.hh"

#include <clean-core/common/assert.hh>
#include <clean-core/common/utility.hh>
#include <shaped-graphics/command_list/command_list.hh>
#include <shaped-graphics/command_list/upload.hh>
#include <shaped-graphics/context/context.hh>
#include <shaped-graphics/context/persistent.hh>
#include <shaped-graphics/raytracing/acceleration_structure.hh>

namespace sg
{
blas_slots::blas_slots(context& ctx, isize capacity) : _ctx(ctx)
{
    CC_ASSERT(capacity >= 1, "blas_slots: the slots hold at least one");
    _addresses
        = _ctx.persistent.create_buffer<gpu_blas_ref>(capacity, buffer_usage::readonly_buffer | buffer_usage::copy_dst);
    _written = cc::vector<gpu_blas_ref>::create_defaulted(capacity);
    _occupants = cc::vector<blas_handle>::create_defaulted(capacity);
    for (auto s = capacity; s > 0; --s)
        _free.push_back(u32(s - 1));
}

u32 blas_slots::assign(command_list& cmd, blas_handle blas)
{
    CC_ASSERT(blas != nullptr && !blas->is_expired(), "blas_slots::assign: the blas is null or expired");
    reclaim();
    if (_free.empty())
        grow();
    auto const slot = _free.back();
    _free.pop_back();
    _written[slot] = {.address = _ctx.blas_address_of(*blas)};
    _occupants[slot] = cc::move(blas);
    ++_assigned;
    _table = nullptr;
    write(cmd, slot);
    return slot;
}

void blas_slots::replace(command_list& cmd, u32 slot, blas_handle blas)
{
    CC_ASSERT(isize(slot) < _occupants.size() && _occupants[slot] != nullptr, "blas_slots::replace: the slot is free");
    CC_ASSERT(blas != nullptr && !blas->is_expired(), "blas_slots::replace: the blas is null or expired");
    reclaim();
    _retired.push_back({.at = _ctx.current_epoch(), .blas = cc::move(_occupants[slot])});
    _written[slot] = {.address = _ctx.blas_address_of(*blas)};
    _occupants[slot] = cc::move(blas);
    _table = nullptr;
    write(cmd, slot);
}

void blas_slots::release(command_list& cmd, u32 slot)
{
    CC_ASSERT(isize(slot) < _occupants.size() && _occupants[slot] != nullptr, "blas_slots::release: the slot is free");
    reclaim();
    _retired.push_back({.slot = slot, .at = _ctx.current_epoch(), .blas = cc::move(_occupants[slot])});
    _occupants[slot] = nullptr;
    _written[slot] = {};
    --_assigned;
    _table = nullptr;
    write(cmd, slot);
}

blas_table_handle const& blas_slots::table()
{
    if (_table == nullptr)
    {
        auto held = cc::vector<blas_handle>();
        held.reserve(_assigned);
        for (auto const& b : _occupants)
            if (b != nullptr)
                held.push_back(b);
        _table = std::make_shared<blas_table const>(cc::move(held), _addresses);
    }
    return _table;
}

void blas_slots::reclaim()
{
    auto const done = u64(_ctx.completed_epoch());
    auto kept = isize(0);
    for (auto i = isize(0); i < _retired.size(); ++i)
    {
        if (u64(_retired[i].at) > done)
        {
            if (kept != i)
                _retired[kept] = cc::move(_retired[i]);
            ++kept;
            continue;
        }
        if (_retired[i].slot != ~0u)
            _free.push_back(_retired[i].slot);
    }
    _retired.resize_down_to(kept);
}

void blas_slots::grow()
{
    auto const before = _occupants.size();
    auto const after = 2 * before;
    _addresses
        = _ctx.persistent.create_buffer<gpu_blas_ref>(after, buffer_usage::readonly_buffer | buffer_usage::copy_dst);
    _written.resize_to_defaulted(after);
    _occupants.resize_to_defaulted(after);
    // grown only with no slot free, so the new ones are all there are, handed out lowest first
    for (auto s = after; s > before; --s)
        _free.push_back(u32(s - 1));
    _whole_unwritten = true;
    _table = nullptr;
}

void blas_slots::write(command_list& cmd, u32 slot)
{
    if (_whole_unwritten)
    {
        cmd.upload.data_to_buffer(_addresses, cc::span<gpu_blas_ref const>(_written));
        _whole_unwritten = false;
        return;
    }
    cmd.upload.data_to_buffer(_addresses, cc::span<gpu_blas_ref const>(&_written[slot], 1), isize(slot));
}
} // namespace sg
