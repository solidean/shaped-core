#include "passes.hh"

#include <clean-core/container/vector.hh>
#include <shaped-graphics-language/ir/ir.hh>

using namespace sgl;
using namespace sgl::ir;

// EMIT-298: a read of GPU memory reads only the parts of its value something reads.
// Lowering reads a buffer's element, or a vector of it, whole, and takes its members and lanes apart afterwards, so a
// writer would read every byte of it; DXC reads only the lanes its program uses.

namespace
{
constexpr auto k_none = 0xffffffffu;

/// The part `k` of a value of type `t`: a member, a column, an element or a lane; none for a scalar.
[[nodiscard]] type_ref part_of(program const& p, type_ref t, u32 k)
{
    auto const& info = p.at(t);
    switch (info.kind)
    {
    case type_kind::vector:
    case type_kind::matrix:
    case type_kind::array:
        return k < info.count ? info.element : type_ref::none;
    case type_kind::structure:
        return k < info.member_count ? p.members[info.first_member + k].type : type_ref::none;
    default:
        return type_ref::none;
    }
}

/// How many parts a value of type `t` holds; 0 for a scalar.
[[nodiscard]] u32 parts_of(program const& p, type_ref t)
{
    auto const& info = p.at(t);
    switch (info.kind)
    {
    case type_kind::vector:
    case type_kind::matrix:
    case type_kind::array:
        return info.count;
    case type_kind::structure:
        return info.member_count;
    default:
        return 0;
    }
}

/// One pass over the program: every load it narrows reads its used parts instead, and the reads of it read those.
class narrowing
{
public:
    /// `counts` is `description_counts` before the first round, since a round's pieces of one description count as
    /// one: the next round restates them by the same parts each time they run.
    narrowing(program& p, lane_reads lanes, cc::span<u32 const> counts) : _p(p), _lanes(lanes), _counts(counts) {}

    /// Whether any load was narrowed; one whose parts are loads of composites leaves those to the next round.
    [[nodiscard]] bool run()
    {
        count_uses();
        _original = u32(_p.instructions.size());
        _alias = cc::vector<u32>::create_filled(_original, k_none);
        _dropped = cc::vector<bool>::create_filled(_original, false);
        _claimed = cc::vector<bool>::create_filled(_original, false);
        _view_load = cc::vector<u32>::create_filled(_original, k_none);
        auto changed = false;
        for (auto const& block : _p.blocks)
            for (auto i = block.first; i < block.first + block.count; ++i)
                if (_p.instructions[i].code == op::load)
                    changed = narrow(i) || changed;
        if (changed)
            rebuild();
        return changed;
    }

private:
    /// A read of a narrowed load: an operation and the position of the view it reads.
    struct use
    {
        u32 user = 0;
        u32 position = 0;
    };
    /// A part the load reads whole, by its path from the loaded value.
    struct part
    {
        u32 path_first = 0;
        u32 path_size = 0;
        type_ref type = type_ref::none;
        u32 value = k_none;
    };
    /// A load narrowed this round, which a debug value of one of its views states by its parts: a range of `_stated`.
    struct narrowed_load
    {
        type_ref type = type_ref::none;
        u32 first = 0;
        u32 count = 0;
    };
    /// What a debug value states of a variable from its leaf on.
    struct piece
    {
        u32 value = 0;
        u32 leaf = 0;
    };
    /// One path a read asks for: a range of `_paths`.
    struct path
    {
        u32 first = 0;
        u32 size = 0;
    };
    /// What a part's reads ask of it, which is never nothing: a part no read asks for is not walked.
    enum class wanted : u8
    {
        some,
        all,
    };

    void count_uses()
    {
        auto const n = _p.instructions.size();
        // what runs or feeds what runs: a read a folded branch or composite left unread asks for no part
        auto is_live = cc::vector<bool>::create_filled(n, false);
        auto stack = cc::vector<u32>();
        for (auto const& block : _p.blocks)
            for (auto i = block.first; i < block.first + block.count; ++i)
                if (has_effect(_p.instructions[i].code))
                {
                    is_live[i] = true;
                    stack.push_back(i);
                }
        while (!stack.empty())
        {
            auto const at = stack.back();
            stack.remove_back();
            auto const& inst = _p.instructions[at];
            auto const operands = _p.operands_of(inst);
            for (auto k = isize(0); k < operands.size(); ++k)
                if (operand_role(inst.code, k) == operand::value && is_operation(value_ref(operands[k])))
                {
                    auto const v = index_of(value_ref(operands[k]));
                    if (!is_live[v])
                    {
                        is_live[v] = true;
                        stack.push_back(v);
                    }
                }
        }
        _use_first = cc::vector<u32>::create_filled(n + 1, 0u);
        auto const each = [&](auto&& visit)
        {
            for (auto const& block : _p.blocks)
                for (auto i = block.first; i < block.first + block.count; ++i)
                {
                    // a debug value counts what it names, which states the parts loaded instead (EMIT-267)
                    if (!is_live[i] && !is_debug(_p.instructions[i].code))
                        continue;
                    auto const& inst = _p.instructions[i];
                    auto const operands = _p.operands_of(inst);
                    for (auto k = isize(0); k < operands.size(); ++k)
                        if (names_a_value(operand_role(inst.code, k)) && is_operation(value_ref(operands[k])))
                            visit(index_of(value_ref(operands[k])), use{.user = i, .position = u32(k)});
                }
        };
        each([&](u32 v, use) { ++_use_first[v + 1]; });
        for (auto i = isize(0); i < n; ++i)
            _use_first[i + 1] += _use_first[i];
        _uses = cc::vector<use>::create_filled(isize(_use_first[n]), use());
        auto cursor = cc::vector<u32>::create_copy_of(cc::span<u32 const>(_use_first));
        each([&](u32 v, use u) { _uses[cursor[v]++] = u; });
    }

    [[nodiscard]] cc::span<use const> uses_of(u32 v) const
    {
        return cc::span<use const>(_uses.data() + _use_first[v], isize(_use_first[v + 1] - _use_first[v]));
    }

    /// Whether `pointer` points into a storage buffer, the only memory whose reads this narrows: DXIL reads a constant
    /// block's row whole whatever it asks, and a variable's leaves are values a writer drops where nothing reads them.
    [[nodiscard]] bool is_into_buffer(value_ref pointer) const
    {
        auto const& t = _p.at(_p.type_of(pointer));
        return t.kind == type_kind::pointer && t.space == storage::storage_buffer;
    }

    /// The type of the part at `at` within a value of type `t`.
    [[nodiscard]] type_ref type_at(type_ref t, cc::span<u32 const> at) const
    {
        for (auto const k : at)
            t = part_of(_p, t, k);
        return t;
    }

    [[nodiscard]] cc::span<u32 const> path_at(u32 first, u32 size) const
    {
        return cc::span<u32 const>(_paths.data() + first, isize(size));
    }

    /// Narrows load `i` where its value is read only through its parts and not all of them; false where it stays.
    bool narrow(u32 i)
    {
        auto const load = _p.instructions[i];
        auto const pointer = value_ref(_p.operands_of(load)[0]);
        if (parts_of(_p, load.type) == 0 || !is_into_buffer(pointer))
            return false;

        // the views of the value: the load, and each copy of it into another layout
        _views.clear();
        _views.push_back(i);
        for (auto const& u : uses_of(i))
            if (_p.instructions[u.user].code == op::copy_logical)
                _views.push_back(u.user);

        // what each read asks: an extract its path, a shuffle each lane it takes of a view
        _paths.clear();
        _asked.clear();
        _reads.clear();
        auto const is_view = [&](u32 raw)
        {
            if (!is_operation(value_ref(raw)))
                return false;
            for (auto const v : _views)
                if (v == index_of(value_ref(raw)))
                    return true;
            return false;
        };
        for (auto const v : _views)
            for (auto const& u : uses_of(v))
            {
                auto const& user = _p.instructions[u.user];
                auto const operands = _p.operands_of(user);
                // EMIT-267: the debug info never changes the code, so a variable a debugger shows sees the parts
                // loaded, which `state_pieces` gives it once the load is narrowed
                if (operand_role(user.code, u.position) == operand::debug)
                    continue;
                if (user.code == op::copy_logical && v == i)
                    continue;
                if (_claimed[u.user])
                    return false; // another load's narrowing rewrites it this round
                if (user.code == op::extract && u.position == 0 && operands.size() >= 2)
                {
                    auto const first = u32(_paths.size());
                    for (auto k = isize(1); k < operands.size(); ++k)
                        _paths.push_back(operands[k]);
                    if (!is_valid(type_at(load.type, path_at(first, u32(operands.size() - 1)))))
                        return false;
                    _asked.push_back({.first = first, .size = u32(operands.size() - 1)});
                    _reads.push_back(u.user);
                    continue;
                }
                if (user.code == op::shuffle && _p.type_of(value_ref(operands[u.position])) == load.type
                    && _p.at(load.type).kind == type_kind::vector)
                {
                    auto const lanes = _p.at(load.type).count;
                    auto const other_lanes = parts_of(_p, _p.type_of(value_ref(operands[1 - u.position])));
                    for (auto k = isize(2); k < operands.size(); ++k)
                    {
                        auto const lane = operands[k];
                        if (lane >= lanes + other_lanes)
                            return false;
                        auto const from = lane < lanes ? 0u : 1u;
                        if (from != u.position)
                            continue;
                        _asked.push_back({.first = u32(_paths.size()), .size = 1});
                        _paths.push_back(lane - from * lanes);
                    }
                    _reads.push_back(u.user);
                    continue;
                }
                return false;
            }
        if (_asked.empty())
            return false;

        _parts.clear();
        _part_paths.clear();
        _prefix.clear();
        auto all = cc::vector<u32>::create_with_capacity(_asked.size());
        for (auto k = u32(0); k < u32(_asked.size()); ++k)
            all.push_back(k);
        if (want(load.type, all) != wanted::some)
            return false;

        // a read of a copy into another layout takes its part across too, which only a composite's copy does; a
        // shuffled view is of the load's own type already
        for (auto const r : _reads)
        {
            auto const& user = _p.instructions[r];
            if (user.code == op::shuffle || index_of(value_ref(_p.operands[user.first])) == i)
                continue;
            auto const at = cc::span<u32 const>(_p.operands.data() + user.first + 1, isize(user.count - 1));
            auto const held = type_at(load.type, at);
            auto const kind = _p.at(held).kind;
            if (held != user.type && kind != type_kind::structure && kind != type_kind::array)
                return false;
        }

        // the parts, each read through a chain of its own where the load stood
        auto base = cc::vector<u32>();
        auto chain_aux = u8(0);
        if (is_operation(pointer) && _p.instructions[index_of(pointer)].code == op::access_chain)
        {
            auto const& chain = _p.instructions[index_of(pointer)];
            for (auto const o : _p.operands_of(chain))
                base.push_back(o);
            chain_aux = chain.aux;
        }
        else
            base.push_back(u32(pointer));
        for (auto& made : _parts)
        {
            auto operands = base;
            for (auto const k : cc::span<u32 const>(_part_paths.data() + made.path_first, isize(made.path_size)))
                operands.push_back(u32(uint_constant(k)));
            auto const chain = add_ahead(i,
                                         {.code = op::access_chain,
                                          .aux = chain_aux,
                                          .guarantee = load.guarantee,
                                          .type = pointer_to(made.type),
                                          .statement = load.statement},
                                         operands);
            u32 const loaded[] = {chain};
            made.value = add_ahead(i,
                                   {.code = op::load,
                                    .aux = load.aux,
                                    .guarantee = load.guarantee,
                                    .type = made.type,
                                    .statement = load.statement},
                                   loaded);
        }

        // each read reads its part
        for (auto const r : _reads)
        {
            // a shuffle of the value with itself is one read
            if (_claimed[r])
                continue;
            _claimed[r] = true;
            auto const user = _p.instructions[r];
            if (user.code == op::shuffle)
                rewrite_shuffle(r, user, is_view);
            else
                rewrite_extract(r, user, load.type);
            _dropped[r] = _alias[r] != k_none;
        }
        // a debug value of a view states the parts loaded instead, which `state_pieces` finds here
        auto const narrowed = u32(_narrowed.size());
        _narrowed.push_back({.type = load.type, .first = u32(_stated.size()), .count = u32(_parts.size())});
        for (auto const& made : _parts)
        {
            auto const first = u32(_stated_paths.size());
            _stated_paths.push_back_range(
                cc::span<u32 const>(_part_paths.data() + made.path_first, isize(made.path_size)));
            _stated.push_back({.path_first = first, .path_size = made.path_size, .type = made.type, .value = made.value});
        }
        // nothing reads the value any more, so neither it nor its copies stay to be narrowed again
        for (auto const v : _views)
        {
            _dropped[v] = true;
            _view_load[v] = narrowed;
        }
        return true;
    }

    /// Where `v` went: what stands for it, through every read replaced by another value.
    [[nodiscard]] u32 standing_for(u32 v) const
    {
        while (v < _original && _alias[v] != k_none)
            v = _alias[v];
        return v;
    }

    /// Whether operand `raw` names an operation that goes, which nothing stands for.
    [[nodiscard]] bool is_gone(u32 raw) const
    {
        if (!is_operation(value_ref(raw)))
            return false;
        auto const v = standing_for(index_of(value_ref(raw)));
        return v < _original && _dropped[v];
    }

    /// EMIT-267: what stays of the value `raw`, from leaf `leaf` of a variable on, as `_pieces`.
    /// A value that stays is itself, and a narrowed load's view is each part loaded.
    /// An extract of a view that nothing runs is each part loaded within what it takes, and a construct nothing runs,
    /// as a split `let` of the load's members is, is what stays of each of its parts.
    /// Anything else that goes is optimized out, as a part not loaded is.
    void state_pieces(u32 raw, u32 leaf)
    {
        if (!is_gone(raw))
        {
            _pieces.push_back({.value = raw, .leaf = leaf});
            return;
        }
        auto const v = standing_for(index_of(value_ref(raw)));
        if (_view_load[v] != k_none)
            return state_parts_within(_narrowed[_view_load[v]], {}, leaf);
        auto const& inst = _p.instructions[v];
        auto const operands = _p.operands_of(inst);
        if (inst.code == op::construct)
        {
            for (auto const o : operands)
            {
                state_pieces(o, leaf);
                leaf += _p.leaves_of(_p.type_of(value_ref(o)));
            }
            return;
        }
        if (inst.code == op::extract && !operands.empty())
        {
            // the extracts that go, back to the view, and the path they take from it
            auto chain = cc::vector<u32>();
            auto at = v;
            while (_view_load[at] == k_none)
            {
                auto const& e = _p.instructions[at];
                if (e.code != op::extract || e.count == 0 || !is_gone(_p.operands[e.first]))
                    return;
                chain.push_back(at);
                at = standing_for(index_of(value_ref(_p.operands[e.first])));
            }
            auto path = cc::vector<u32>();
            for (auto k = chain.size(); k-- > 0;)
            {
                auto const& e = _p.instructions[chain[k]];
                path.push_back_range(cc::span<u32 const>(_p.operands.data() + e.first + 1, isize(e.count - 1)));
            }
            return state_parts_within(_narrowed[_view_load[at]], path, leaf);
        }
    }

    /// EMIT-267: the parts of a value of type `t`, from leaf `first` of the variable `named` describes on, that no piece
    /// of `_pieces` gives, each stated optimized out ahead of instruction `at` as the largest part holding none.
    /// Each is a part of the value's own type, so the program gains no type a writer would declare for it.
    void state_gaps(u32 at, instruction const& named, type_ref t, u32 first)
    {
        auto const end = first + _p.leaves_of(t);
        auto given = u32(0);
        for (auto const& s : _pieces)
        {
            auto const from = s.leaf;
            auto const to = s.leaf + _p.leaves_of(_p.type_of(value_ref(s.value)));
            if (from < end && first < to)
                given += cc::min(to, end) - cc::max(from, first);
        }
        if (given >= end - first)
            return;
        if (given == 0 && !_p.at(t).is_debug_only && _p.is_plain_data(t))
        {
            u32 const stated[] = {_p.operands[named.first], u32(value_ref::none), first, u32(t)};
            (void)add_ahead(at, {.code = op::debug_value, .type = type_ref::none, .statement = named.statement}, stated);
            return;
        }
        auto leaf = first;
        for (auto k = u32(0); k < parts_of(_p, t); ++k)
        {
            auto const part = part_of(_p, t, k);
            state_gaps(at, named, part, leaf);
            leaf += _p.leaves_of(part);
        }
    }

    /// Each part `load` loaded within the part at `path`, from leaf `leaf` of a variable on, as `_pieces`.
    void state_parts_within(narrowed_load const& load, cc::span<u32 const> path, u32 leaf)
    {
        auto const within = type_at(load.type, path);
        for (auto s = load.first; s < load.first + load.count; ++s)
        {
            auto const& made = _stated[isize(s)];
            auto const at = cc::span<u32 const>(_stated_paths.data() + made.path_first, isize(made.path_size));
            if (at.size() < path.size())
                continue; // a part holding more than `path`, which no value takes the piece of
            auto matches = true;
            for (auto k = isize(0); k < path.size() && matches; ++k)
                matches = at[k] == path[k];
            if (matches)
            {
                auto const below = at.subspan({.offset = path.size(), .size = at.size() - path.size()});
                _pieces.push_back({.value = made.value, .leaf = leaf + leaf_offset(within, below)});
            }
        }
    }

    /// The first leaf of the part at `at` within a value of type `t`, counting the leaves of the parts before it.
    [[nodiscard]] u32 leaf_offset(type_ref t, cc::span<u32 const> at) const
    {
        auto leaf = u32(0);
        for (auto const k : at)
        {
            auto const& info = _p.at(t);
            if (info.kind == type_kind::structure)
                for (auto m = u32(0); m < k; ++m)
                    leaf += _p.leaves_of(_p.members[info.first_member + m].type);
            else
                leaf += k * _p.leaves_of(info.element);
            t = part_of(_p, t, k);
        }
        return leaf;
    }

    /// What the reads `asked` ask of the part at `_prefix`, of type `t`; adds every part read whole below it to `_parts`.
    /// A part all of whose parts are read is read whole itself.
    wanted want(type_ref t, cc::span<u32 const> asked)
    {
        auto const depth = _prefix.size();
        for (auto const a : asked)
            if (_asked[a].size == u32(depth))
                return wanted::all;
        auto const count = parts_of(_p, t);
        // a writer that joins no neighbouring reads reads a vector whole where it reads more than one lane of it
        if (_lanes == lane_reads::one_alone && _p.at(t).kind == type_kind::vector)
            for (auto const a : asked)
                if (_paths[isize(_asked[a].first) + depth] != _paths[isize(_asked[asked[0]].first) + depth])
                    return wanted::all;
        auto every = true;
        auto const parts_before = _parts.size();
        auto below = cc::vector<u32>();
        for (auto k = u32(0); k < count; ++k)
        {
            below.clear();
            for (auto const a : asked)
                if (_paths[isize(_asked[a].first) + depth] == k)
                    below.push_back(a);
            if (below.empty())
            {
                every = false;
                continue;
            }
            _prefix.push_back(k);
            auto const w = want(part_of(_p, t, k), below);
            if (w == wanted::all)
            {
                auto const first = u32(_part_paths.size());
                _part_paths.push_back_range(_prefix);
                _parts.push_back({.path_first = first, .path_size = u32(_prefix.size()), .type = part_of(_p, t, k)});
            }
            else
                every = false;
            _prefix.remove_back();
        }
        if (every)
        {
            _parts.resize_down_to(parts_before);
            return wanted::all;
        }
        return wanted::some;
    }

    /// The part whose path starts `at`, and how long that path is.
    [[nodiscard]] part const& part_holding(cc::span<u32 const> at) const
    {
        for (auto const& made : _parts)
        {
            if (made.path_size > u32(at.size()))
                continue;
            auto matches = true;
            for (auto k = u32(0); k < made.path_size && matches; ++k)
                matches = _part_paths[isize(made.path_first + k)] == at[k];
            if (matches)
                return made;
        }
        CC_UNREACHABLE("a read of a narrowed load asks for a part no read asked for");
    }

    void rewrite_extract(u32 r, instruction const& user, type_ref loaded)
    {
        auto const at = cc::vector<u32>::create_copy_of(
            cc::span<u32 const>(_p.operands.data() + user.first + 1, isize(user.count - 1)));
        auto const& made = part_holding(at);
        auto const rest = cc::span<u32 const>(at).subspan(
            {.offset = isize(made.path_size), .size = at.size() - isize(made.path_size)});
        auto const held = type_at(loaded, at);
        if (rest.empty())
        {
            if (held == user.type)
                _alias[r] = made.value;
            else
            {
                u32 const copied[] = {made.value};
                _alias[r] = add_ahead(
                    r,
                    {.code = op::copy_logical, .guarantee = user.guarantee, .type = user.type, .statement = user.statement},
                    copied);
            }
            return;
        }
        if (held == user.type)
        {
            // the extract stays, of the part, with what is left of its path
            _p.operands[user.first] = made.value;
            for (auto k = isize(0); k < rest.size(); ++k)
                _p.operands[isize(user.first) + 1 + k] = rest[k];
            _p.instructions[r].count = u32(1 + rest.size());
            return;
        }
        auto operands = cc::vector<u32>();
        operands.push_back(made.value);
        operands.push_back_range(rest);
        auto const extracted = add_ahead(
            r, {.code = op::extract, .guarantee = user.guarantee, .type = held, .statement = user.statement}, operands);
        u32 const copied[] = {extracted};
        _alias[r] = add_ahead(
            r, {.code = op::copy_logical, .guarantee = user.guarantee, .type = user.type, .statement = user.statement},
            copied);
    }

    template <class IsView>
    void rewrite_shuffle(u32 r, instruction const& user, IsView const& is_view)
    {
        auto const a = _p.operands[user.first];
        auto const b = _p.operands[user.first + 1];
        auto const lanes = parts_of(_p, _p.type_of(value_ref(a)));
        auto const scalar = _p.at(user.type).element;
        auto values = cc::vector<u32>();
        for (auto k = u32(2); k < user.count; ++k)
        {
            auto const lane = _p.operands[user.first + k];
            auto const from = lane < lanes ? a : b;
            auto const at = lane < lanes ? lane : lane - lanes;
            if (is_view(from))
            {
                u32 const path[] = {at};
                values.push_back(part_holding(path).value);
                continue;
            }
            u32 const extracted[] = {from, at};
            values.push_back(add_ahead(
                r, {.code = op::extract, .guarantee = user.guarantee, .type = scalar, .statement = user.statement},
                extracted));
        }
        _alias[r] = add_ahead(
            r, {.code = op::construct, .guarantee = user.guarantee, .type = user.type, .statement = user.statement},
            values);
    }

    /// Adds `made` of `operands` to stand ahead of instruction `at`, after what stands there already.
    u32 add_ahead(u32 at, instruction made, cc::span<u32 const> operands)
    {
        made.first = u32(_p.operands.size());
        made.count = u32(operands.size());
        _p.operands.push_back_range(operands);
        auto const index = u32(_p.instructions.size());
        _p.instructions.push_back(made);
        _ahead.push_back({.at = at, .made = index});
        return index;
    }

    [[nodiscard]] value_ref uint_constant(u32 k)
    {
        auto const t = type_of({.kind = type_kind::int_, .width = 32});
        for (auto c = isize(0); c < _p.constants.size(); ++c)
        {
            auto const& known = _p.constants[c];
            if (known.type == t && !known.is_null && !known.is_undefined && known.low == k && known.high == 0)
                return constant_at(u32(c));
        }
        _p.constants.push_back({.type = t, .low = k});
        return constant_at(u32(_p.constants.size() - 1));
    }

    [[nodiscard]] type_ref pointer_to(type_ref element)
    {
        return type_of({.kind = type_kind::pointer, .space = storage::storage_buffer, .element = element});
    }

    /// The program's type of that shape, made where it has none; a debug variable's types are never the program's.
    [[nodiscard]] type_ref type_of(type const& shape)
    {
        for (auto t = isize(0); t < _p.types.size(); ++t)
        {
            auto const& known = _p.types[t];
            if (!known.is_debug_only && known.kind == shape.kind && known.width == shape.width
                && known.is_signed == shape.is_signed && known.space == shape.space && known.element == shape.element
                && known.count == shape.count && known.stride == shape.stride)
                return type_ref(t);
        }
        _p.types.push_back(shape);
        return type_ref(_p.types.size() - 1);
    }

    /// The tables again, each made operation ahead of the one it stands before, and each replaced read's reads moved to
    /// what replaces it.
    void rebuild()
    {
        // an unread operation that read what goes goes too, and so does what reads it in turn; a debug value is
        // stated again below instead
        for (auto changed = true; changed;)
        {
            changed = false;
            for (auto const& block : _p.blocks)
                for (auto i = block.first; i < block.first + block.count; ++i)
                {
                    if (_dropped[i] || is_debug(_p.instructions[i].code))
                        continue;
                    auto const& inst = _p.instructions[i];
                    auto const operands = _p.operands_of(inst);
                    for (auto k = isize(0); k < operands.size() && !_dropped[i]; ++k)
                    {
                        if (!names_a_value(operand_role(inst.code, k)) || !is_operation(value_ref(operands[k])))
                            continue;
                        auto v = index_of(value_ref(operands[k]));
                        while (v < _original && _alias[v] != k_none)
                            v = _alias[v];
                        if (v < _original && _dropped[v])
                        {
                            _dropped[i] = true;
                            changed = true;
                        }
                    }
                }
        }

        // EMIT-267: a debug value of what goes states what stays of it instead, each piece from its leaf on, and what
        // stays of nothing is optimized out
        for (auto const& block : _p.blocks)
            for (auto i = block.first; i < block.first + block.count; ++i)
            {
                auto const named = _p.instructions[i];
                if (named.code != op::debug_value || _dropped[i] || !is_gone(_p.operands[named.first + 1]))
                    continue;
                auto const variable = _p.operands[named.first];
                auto const value = _p.operands[named.first + 1];
                auto const leaf = _p.operands[named.first + 2];
                _pieces.clear();
                state_pieces(value, leaf);
                for (auto const& s : _pieces)
                {
                    u32 const stated[] = {variable, s.value, s.leaf, u32(type_ref::none)};
                    (void)add_ahead(i, {.code = op::debug_value, .type = type_ref::none, .statement = named.statement},
                                    stated);
                }
                if (states_undefined(_counts, variable))
                    state_gaps(i, named, _p.type_of(value_ref(value)), leaf);
                _dropped[i] = true;
            }

        auto const total = u32(_p.instructions.size());
        // each operation's made ones, as one run per position, in the order they were made
        _ahead_first = cc::vector<u32>::create_filled(_original + 1, 0u);
        for (auto const& a : _ahead)
            ++_ahead_first[a.at + 1];
        for (auto i = u32(0); i < _original; ++i)
            _ahead_first[i + 1] += _ahead_first[i];
        auto made = cc::vector<u32>::create_filled(_ahead.size(), 0u);
        auto cursor = cc::vector<u32>::create_copy_of(cc::span<u32 const>(_ahead_first));
        for (auto const& a : _ahead)
            made[cursor[a.at]++] = a.made;

        auto place = cc::vector<u32>::create_filled(total, k_none);
        auto next = u32(0);
        auto const order = blocks_in_order(_p);
        for (auto const b : order)
        {
            auto const& block = _p.blocks[isize(b)];
            for (auto i = block.first; i < block.first + block.count; ++i)
            {
                for (auto m = _ahead_first[i]; m < _ahead_first[i + 1]; ++m)
                    place[made[m]] = next++;
                if (!_dropped[i])
                    place[i] = next++;
            }
        }
        auto const resolved = [&](u32 v)
        {
            while (v < _original && _alias[v] != k_none)
                v = _alias[v];
            return place[v];
        };
        auto kept = cc::vector<instruction>::create_with_capacity(isize(next));
        auto operands = cc::vector<u32>::create_with_capacity(_p.operands.size());
        auto const take = [&](u32 i)
        {
            auto inst = _p.instructions[i];
            auto const held = _p.operands_of(inst);
            auto const first = u32(operands.size());
            for (auto k = isize(0); k < held.size(); ++k)
            {
                auto o = held[k];
                if (names_a_value(operand_role(inst.code, k)) && is_operation(value_ref(o)))
                    o = resolved(index_of(value_ref(o)));
                operands.push_back(o);
            }
            inst.first = first;
            kept.push_back(inst);
        };
        for (auto const b : order)
        {
            auto& block = _p.blocks[isize(b)];
            auto const start = u32(kept.size());
            for (auto i = block.first; i < block.first + block.count; ++i)
            {
                for (auto m = _ahead_first[i]; m < _ahead_first[i + 1]; ++m)
                    take(made[m]);
                if (!_dropped[i])
                    take(i);
            }
            block.first = start;
            block.count = u32(kept.size()) - start;
        }
        _p.instructions = cc::move(kept);
        _p.operands = cc::move(operands);
    }

    struct ahead
    {
        u32 at = 0;
        u32 made = 0;
    };

    program& _p;
    lane_reads _lanes;
    cc::span<u32 const> _counts;
    u32 _original = 0;
    cc::vector<u32> _use_first;
    cc::vector<use> _uses;
    cc::vector<u32> _ahead_first;
    cc::vector<ahead> _ahead;
    cc::vector<u32> _alias;
    cc::vector<bool> _claimed;
    /// A narrowed load, its copies and the reads of them something else now stands for, which the tables leave out.
    cc::vector<bool> _dropped;
    /// Each view of a load narrowed this round: its position in `_narrowed`; none for any other operation.
    cc::vector<u32> _view_load;
    cc::vector<narrowed_load> _narrowed;
    /// The parts of every load narrowed this round, each with its path, a range of `_stated_paths`.
    cc::vector<part> _stated;
    cc::vector<u32> _stated_paths;
    /// One debug value's, reused.
    cc::vector<piece> _pieces;
    // one load's, reused
    cc::vector<u32> _views;
    cc::vector<u32> _paths;
    cc::vector<path> _asked;
    cc::vector<u32> _reads;
    cc::vector<part> _parts;
    cc::vector<u32> _part_paths;
    cc::vector<u32> _prefix;
};
} // namespace

void sgl::ir::load_used_parts(program& p, lane_reads lanes)
{
    auto const counts = description_counts(p);
    while (narrowing(p, lanes, counts).run())
    {
    }
}
