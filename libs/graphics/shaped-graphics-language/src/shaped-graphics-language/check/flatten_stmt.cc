#include <shaped-graphics-language/check/impl/flattener.hh>

using namespace sgl;
using namespace sgl::check;
using namespace sgl::check::impl;

auto sgl::check::impl::flattener::flatten_body(ast::body const& body) -> ast::range_of<flat_stmt_id>
{
    auto const outer = cc::move(block);
    block = {};
    for (auto const stmt : ast().at(body.statements))
    {
        // CHK-389: in a copy, what follows a constant exit is never written, so no rule judges it
        if (unrolled_depth > 0 && !block.empty() && certain_exit(block.back()).has_value())
            break;
        flatten_stmt(stmt);
    }
    auto const range = add_list(block);
    block = cc::move(outer);
    return range;
}

void sgl::check::impl::flattener::flatten_return(origin from, ast::expr_id value)
{
    // by value: flattening the value may inline a call, whose frame moves the vector this frame lives in
    auto const return_label = current()->return_label;
    auto const result_type = current()->result;
    auto result = flat_expr_id::none;
    if (ast::is_valid(value))
        result = flatten_expr(value);
    // CHK-345: the entry point's own report, decided by the fused any hit before it leaves
    if (fused.has_value() && is_root_frame() && is_valid(result))
        result = decide_report(from, result);
    // CHK-418: the one color a pixel stage gives is its minted struct's one member
    if (is_valid(pixel_targets) && is_root_frame() && is_valid(result))
    {
        flat_expr_id const color[] = {result};
        result = add_expr(pixel_targets, from.expr, flat_construct{.arguments = add_list(color)});
    }
    // EMIT-278: a return out of a native candidate loop's body aborts the traversal first
    abort_crossed(from, return_label, &result);
    if (is_valid(return_label))
        add_stmt(from, flat_leave{.target = return_label, .value = result});
    else
        add_stmt(from, flat_return{.value = result});
}

void sgl::check::impl::flattener::flatten_if(origin from, cc::span<ast::if_branch const> branches, bool is_const)
{
    if (branches.empty())
        return;
    auto const& first = branches.front();
    // a stray `else` was reported by the AST pass, and no sound body holds one
    if (!ast::is_valid(first.condition))
    {
        mark_failed();
        return;
    }
    auto const first_expr = entry.exprs.size();
    auto const condition = flatten_expr(first.condition);
    auto const rest = branches.subspan({.offset = 1, .size = branches.size() - 1});
    // CHK-356: only the side a constant takes is flattened, so nothing judges what the other side would use
    if (auto const taken = constant_condition(condition); taken.has_value())
    {
        if (taken.value())
        {
            // EMIT-266: what the branches after it consult is a variant, where a grant can make it false
            auto const after = ast::index_of(first.condition) * 2 + 1;
            if (!rest.empty() && could_take(condition, first_expr, false))
            {
                if (!ast::is_valid(rest.front().condition))
                    probe_consults(after, [&](flattener& p) { (void)p.flatten_body(rest.front().then); });
                else
                    probe_consults(after, [&](flattener& p) { p.flatten_if(from, rest, false); });
            }
            return add_taken(from, granting(first.condition, [&] { return flatten_body(first.then); }));
        }
        if (could_take(condition, first_expr, true))
            probe_consults(ast::index_of(first.condition) * 2, [&](flattener& p)
                           { (void)p.granting(first.condition, [&] { return p.flatten_body(first.then); }); });
        if (!rest.empty() && !ast::is_valid(rest.front().condition))
            return add_taken(from, flatten_body(rest.front().then));
        return flatten_if(from, rest, is_const);
    }
    // CHK-425: a `const if` keeps no branch it cannot decide
    if (is_const)
    {
        unroll_reports.push_back({.file = file(),
                                  .where = c.span_of(file(), first.condition),
                                  .detail = "a const if decides each condition once the function is inlined: a "
                                            "literal, a const, an option, a literal argument, or a pure builtin "
                                            "of those",
                                  .site = innermost_call()});
        mark_failed();
        meets_error = true;
        return;
    }
    auto const then_body = granting(first.condition, [&] { return flatten_body(first.then); });

    auto else_body = ast::range_of<flat_stmt_id>();
    if (!rest.empty() && !ast::is_valid(rest.front().condition))
        else_body = flatten_body(rest.front().then);
    else if (!rest.empty())
    {
        auto const outer = cc::move(block);
        block = {};
        flatten_if(from, rest);
        else_body = add_list(block);
        block = cc::move(outer);
    }
    add_stmt(from, flat_if{.condition = condition, .then_body = then_body, .else_body = else_body});
}

void sgl::check::impl::flattener::flatten_assign(origin from, ast::assign_stmt const& assign)
{
    for (auto const& t : c.out.texel_stores)
        if (t.place == assign.target && t.file == file())
            return flatten_texel_store(from, assign, t);
    if (is_swizzled(assign.target) && sgl::is_valid(assign.op))
        return flatten_swizzle_assign(from, assign, c.text_of(file(), c.file_of(file()).at(assign.op).where));
    // CHK-543: a part of a field of a case is assigned through the field decoded
    if (auto const field = variant_part_of(assign.target); ast::is_valid(field) && sgl::is_valid(assign.op))
    {
        if (!flatten_variant_part_assign(from, assign, field))
            mark_failed();
        return;
    }
    // CHK-543: a field of a case is assigned word by word
    if (tables().target_at(assign.target).kind == target_kind::variant_field && sgl::is_valid(assign.op))
    {
        if (!flatten_variant_assign(from, assign))
            mark_failed();
        return;
    }
    auto const place = flatten_expr(assign.target);
    auto value = flatten_expr(assign.value);
    auto const op = sgl::is_valid(assign.op) ? c.text_of(file(), c.file_of(file()).at(assign.op).where) : "";
    if (!is_valid(place) || !is_valid(value) || op.empty())
    {
        mark_failed();
        return;
    }
    if (op != "=")
    {
        type_id const types[] = {entry.at(place).type, entry.at(value).type};
        auto const callee = c.find_operator(file(), op.subview({.offset = 0, .size = op.size() - 1}), types);
        if (!is_valid(callee))
        {
            mark_failed();
            return;
        }
        flat_expr_id const arguments[] = {read_of_place(place, assign.target), value};
        value = builtin_call(assign.value, callee, arguments);
    }
    // CHK-549: a field with a range holds a value of it
    if (auto const& t = tables().target_at(assign.target); t.kind == target_kind::field && is_valid(t.symbol))
        if (auto const& owner = c.out.at(c.out.at(t.symbol).type); t.index < i32(owner.members.count))
            value = guard_range(value, c.out.at(owner.members)[t.index], assign.value);
    judge_decision_store(place, assign.target);
    add_stmt(from, flat_assign{.place = place, .value = value});
}

void sgl::check::impl::flattener::flatten_texel_store(origin from, ast::assign_stmt const& assign, texel_store const& t)
{
    auto const& store = c.out.call_records[t.store];
    if (t.load < 0)
    {
        add_stmt(from, flat_eval{.value = flatten_bound_call(assign.target, checked_module::void_type, store)});
        return;
    }
    auto const& load = c.out.call_records[t.load];
    auto coordinates = flatten_written(c.out.at(load.written));
    for (auto i = isize(0); i < coordinates.size(); ++i)
    {
        if (!is_valid(coordinates[i]))
        {
            mark_failed();
            return;
        }
        if (i == 0)
        {
            coordinates[i] = with_bound_index(coordinates[i], assign.target);
            continue;
        }
        if (is_substitutable(coordinates[i]))
            continue;
        auto const local = add_local(local_kind::temporary, "coordinate", entry.at(coordinates[i]).type);
        add_stmt(from, flat_let{.local = local, .value = coordinates[i]});
        coordinates[i] = local_ref(local, assign.target);
    }
    auto const texel = tables().type_at(assign.target);
    auto const loaded = target_call(assign.target, texel, load.callee, coordinates, c.out.at(load.slots));
    auto const value = flatten_expr(assign.value);
    auto const op = c.text_of(file(), c.file_of(file()).at(assign.op).where);
    type_id const types[] = {texel, is_valid(value) ? entry.at(value).type : type_id::none};
    auto const operator_callee = c.find_operator(file(), op.subview({.offset = 0, .size = op.size() - 1}), types);
    if (!is_valid(loaded) || !is_valid(value) || !is_valid(operator_callee))
    {
        mark_failed();
        return;
    }
    flat_expr_id const operands[] = {loaded, value};
    auto const combined = builtin_call(assign.value, operator_callee, operands);

    // the store's written arguments are the load's, then the value
    auto values = cc::vector<flat_expr_id>();
    for (auto const coordinate : coordinates)
        values.push_back(again(coordinate, assign.target));
    values.push_back(combined);
    add_stmt(from, flat_eval{.value = target_call(assign.target, checked_module::void_type, store.callee, values,
                                                  c.out.at(store.slots))});
}

auto sgl::check::impl::flattener::read_of_place(flat_expr_id place, ast::expr_id target) -> flat_expr_id
{
    // a `mut` parameter names a place whose indices were evaluated when it was bound (`pin_place`)
    if (is_valid(place) && ast().at(target).node.is<ast::name>())
        return again(place, target);
    if (has_array_index(place))
        return reread(place, target);
    if (!is_valid(place) || !entry.at(place).node.is<flat_buffer_element>())
        return flatten_expr(target);

    // by value: evaluating once adds nodes, and the arrays move
    auto const x = entry.at(place);
    auto const element = x.node.as<flat_buffer_element>();
    auto const& indexed = ast().at(target).node.as<ast::index>();
    auto const arguments = ast().at(indexed.arguments);
    if (arguments.size() != 1)
        return fail();

    auto const once = evaluate_once(element.index, "index", arguments[0].value);
    entry.exprs[index_of(place)].node = flat_buffer_element{.buffer = element.buffer, .index = once.first};
    auto const buffer = entry.at(element.buffer);
    auto const buffer_again = add_expr(buffer.type, indexed.object, buffer.node);
    auto const index_again = once.later == once.first ? again(once.first, arguments[0].value) : once.later;
    return add_expr(x.type, target, flat_buffer_element{.buffer = buffer_again, .index = index_again});
}

auto sgl::check::impl::flattener::has_array_index(flat_expr_id id) const -> bool
{
    for (auto depth = 0; is_valid(id) && depth < k_max_inline_depth; ++depth)
    {
        auto const& node = entry.at(id).node;
        if (node.is<flat_element>())
            return true;
        auto const* const member = node.try_as<flat_member>();
        if (member == nullptr)
            return false;
        id = member->object;
    }
    return false;
}

auto sgl::check::impl::flattener::reread(flat_expr_id id, ast::expr_id from) -> flat_expr_id
{
    // by value: evaluating once adds nodes, and the arrays move
    auto const x = entry.at(id);
    if (auto const* const member = x.node.try_as<flat_member>())
    {
        auto const index = member->member;
        auto const letters = member->letters;
        auto const object = reread(member->object, from);
        return add_expr(x.type, from, flat_member{.object = object, .member = index, .letters = letters});
    }
    if (auto const* const element = x.node.try_as<flat_element>())
    {
        auto const object = reread(element->object, from);
        auto const once = evaluate_once(element->index, "index", from);
        entry.exprs[index_of(id)].node = flat_element{.object = element->object, .index = once.first};
        auto const index = once.later == once.first ? again(once.first, from) : once.later;
        return add_expr(x.type, from, flat_element{.object = object, .index = index});
    }
    // a local and a binding's member, `@workgroup` memory among them, hold nothing to evaluate
    if (x.node.is<flat_local_ref>() || x.node.is<flat_binding_member>())
        return again(id, from);
    return fail();
}

auto sgl::check::impl::flattener::innermost_call() const -> call_site
{
    auto const chain = entry.at(frames.back().chain);
    return chain.empty() ? call_site{} : chain[chain.size() - 1];
}

auto sgl::check::impl::flattener::constant_int(flat_expr_id bound) const -> cc::optional<i32>
{
    if (!is_valid(bound) || !is_constant(c.out, entry, bound))
        return {};
    auto const o = evaluate_constant(c.out, entry, bound);
    if (o.status != run_status::ok || o.result.leaves.size() != 1 || o.result.leaves[0].kind != value_kind::scalar_int)
        return {};
    return o.result.leaves[0].as_int();
}

auto sgl::check::impl::flattener::certain_exit(flat_stmt_id id) const -> cc::optional<label_id>
{
    auto const& node = entry.at(id).node;
    if (auto const* const leave = node.try_as<flat_leave>())
        return leave->target;
    if (auto const* const next = node.try_as<flat_continue>())
        return next->target;
    if (node.is<flat_return>())
        return label_id::none;
    if (auto const* const b = node.try_as<flat_block>())
    {
        auto const exit = certain_exit(b->body);
        if (exit.has_value() && exit.value() == b->label)
            return {};
        return exit;
    }
    if (auto const* const branch = node.try_as<flat_if>())
    {
        auto const then_exit = certain_exit(branch->then_body);
        if (then_exit.has_value() && then_exit == certain_exit(branch->else_body))
            return then_exit;
    }
    return {};
}

auto sgl::check::impl::flattener::certain_exit(ast::range_of<flat_stmt_id> body) const -> cc::optional<label_id>
{
    for (auto const stmt : entry.at(body))
        if (auto const exit = certain_exit(stmt); exit.has_value())
            return exit;
    return {};
}

void sgl::check::impl::flattener::flatten_unrolled_for(origin from,
                                                       ast::stmt_id id,
                                                       ast::for_stmt const& loop,
                                                       flat_expr_id first,
                                                       flat_expr_id end,
                                                       bool is_inclusive,
                                                       bool counts_values)
{
    if (!is_valid(first) || !is_valid(end))
    {
        mark_failed();
        return;
    }
    end = within_max_iterations(id, first, end, loop.iterable);
    auto const low = constant_int(first);
    auto const high = constant_int(end);
    auto const range_file = file();
    auto const range_where = c.span_of(range_file, loop.iterable);
    if ((!low.has_value() || !high.has_value()) && looped_around.has_value())
    {
        auto const& around = looped_around.value();
        unroll_reports.push_back(
            {.kind = diagnostic_kind::unroll_too_long,
             .file = range_file,
             .where = range_where,
             .detail = cc::format("an unrolled for runs over a constant range, and this one is no constant inside "
                                  "the unrolled for over `{}`, which is written as a loop, so this one is written "
                                  "as a loop too",
                                  c.text_of(around.file, around.where)),
             .site = innermost_call()});
        return flatten_fallen_back_for(
            loop, [&] { flatten_looped_for(from, id, loop, first, end, is_inclusive, counts_values); });
    }
    if (!low.has_value() || !high.has_value())
    {
        unroll_reports.push_back({.file = range_file,
                                  .where = range_where,
                                  .detail = "an unrolled for runs over a constant range: both bounds are int "
                                            "constants once the function is inlined, such as `0 ..< taps` with "
                                            "`taps` a const",
                                  .site = innermost_call()});
        mark_failed();
        meets_error = true;
        return;
    }
    // in 64 bits, since a range may hold more values than an int counts
    auto const count = cc::max(i64(0), i64(high.value()) - i64(low.value()));
    unroll_copies(from, id, loop, low.value(), count, entry.at(first).type,
                  [&] { flatten_looped_for(from, id, loop, first, end); });
}

void sgl::check::impl::flattener::unroll_copies(origin from,
                                                ast::stmt_id id,
                                                ast::for_stmt const& loop,
                                                i32 low,
                                                i64 count,
                                                type_id type,
                                                cc::function_ref<void()> as_loop)
{
    auto const range_file = file();
    auto const range_where = c.span_of(range_file, loop.iterable);
    // the copies around it are at most k_max_unrolled, so this cannot overflow either
    auto const copies = count * unrolled_copies;
    if (copies > k_max_unrolled)
    {
        auto const detail
            = unrolled_copies == 1
                ? cc::format("an unrolled for writes its body at most {} times, and this range holds {}, so it is "
                             "written as a loop",
                             k_max_unrolled, count)
                : cc::format("an unrolled for writes its body at most {} times, counted once per copy of the "
                             "unrolled loops around it, and this range of {} inside {} copies would write {}, so "
                             "it is written as a loop",
                             k_max_unrolled, count, unrolled_copies, copies);
        unroll_reports.push_back({.kind = diagnostic_kind::unroll_too_long,
                                  .file = range_file,
                                  .where = range_where,
                                  .detail = detail,
                                  .site = innermost_call()});
        return flatten_fallen_back_for(loop, as_loop);
    }

    auto const walk = take_walk();
    auto const* const n = ast::is_valid(loop.variable) ? ast().at(loop.variable).node.try_as<ast::name>() : nullptr;
    auto const index_from = ast::is_valid(loop.variable) ? loop.variable : loop.iterable;
    // every read of the variable is the literal of the copy being written, which a copy rebinds
    auto const slot = current()->bound.size();
    // EMIT-267: each copy's literal is a read of the counter the source wrote, which a debugger lists
    if (n != nullptr)
        current()->bound.push_back(
            {.where = {.kind = target_kind::local, .index = i32(id)},
             .described = walk.has_value() ? local_id::none : add_described_local(c.text_of(file(), n->where), type)});
    // what a copy binds is its own: a lookup takes the first binding of a name, so the next copy must not see it
    auto const bound_before_body = current()->bound.size();

    auto const label = add_label("unrolled");
    auto const outer = cc::move(block);
    block = {};
    auto const copies_around = unrolled_copies;
    unrolled_copies = copies;
    for (auto i = i64(0); i < count; ++i)
    {
        if (n != nullptr)
        {
            auto const k = add_expr(type, index_from, flat_int_literal{.value = i32(i64(low) + i)});
            current()->bound[slot].literal = walk.has_value() ? walked(walk.value(), k, index_from) : k;
        }
        auto const copy = add_label("unrolled_index");
        current()->loops.push_back({.loop = label, .continue_block = copy});
        ++unrolled_depth;
        auto const body = flatten_body(loop.body);
        --unrolled_depth;
        current()->loops.remove_back();
        current()->bound.resize_down_to(bound_before_body);
        add_stmt(from, flat_block{.label = copy, .body = body});
        // a copy that leaves the loop whatever runs, such as one a constant `break` ends, has no copy after it
        auto const exit = certain_exit(body);
        if (exit.has_value() && exit.value() != copy)
            break;
    }
    unrolled_copies = copies_around;
    auto const written = add_list(block);
    block = cc::move(outer);
    add_stmt(from, flat_block{.label = label, .body = written});
}

void sgl::check::impl::flattener::flatten_fallen_back_for(ast::for_stmt const& loop, cc::function_ref<void()> as_loop)
{
    auto const around = looped_around;
    looped_around = looped_unroll{.file = file(), .where = c.span_of(file(), loop.iterable)};
    as_loop();
    looped_around = around;
}

void sgl::check::impl::flattener::flatten_partial_for(origin from,
                                                      ast::stmt_id id,
                                                      ast::for_stmt const& loop,
                                                      flat_expr_id first,
                                                      flat_expr_id end,
                                                      bool is_inclusive,
                                                      i32 n,
                                                      cc::function_ref<void()> as_loop,
                                                      bool counts_values)
{
    // a walk's range, which its `as_loop` sets again where it falls back
    auto const walked_range = pending_range;
    pending_range = {};
    if (!is_valid(first) || !is_valid(end))
    {
        mark_failed();
        return;
    }
    auto const where = loop.iterable;
    auto const type = entry.at(first).type;
    auto const bound = max_iterations_of(id);
    auto const low = constant_int(first);
    auto const high = constant_int(end);
    // the number of values where both bounds are constants, in 64 bits, since a range may hold more than an int counts;
    // a walk's counting range `0 ..= end` reads `end` as a `uint`
    auto count = cc::optional<i64>();
    if (low.has_value() && high.has_value())
    {
        auto values = counts_values ? i64(u32(high.value())) + 1
                                    : cc::max(i64(0), i64(high.value()) - i64(low.value()) + (is_inclusive ? 1 : 0));
        if (bound.has_value())
            values = cc::min(values, i64(bound.value()));
        count = values;
    }
    // CHK-578: a range of constants holding no more than n values is CHK-389's copies
    if (count.has_value() && count.value() <= n)
        return unroll_copies(from, id, loop, low.value(), count.value(), type, as_loop);
    // CHK-578: the body is written n + 1 times, which CHK-389's limit counts as that many copies
    auto const copies = (i64(n) + 1) * unrolled_copies;
    if (copies > k_max_unrolled)
    {
        auto const detail
            = unrolled_copies == 1
                ? cc::format("an unrolled for writes its body at most {} times, and unrolling by {} writes it {} "
                             "times, so it is written as a loop",
                             k_max_unrolled, n, n + 1)
                : cc::format("an unrolled for writes its body at most {} times, counted once per copy of the "
                             "unrolled loops around it, and unrolling by {} inside {} copies would write {}, so it "
                             "is written as a loop",
                             k_max_unrolled, n, unrolled_copies, copies);
        unroll_reports.push_back({.kind = diagnostic_kind::unroll_too_long,
                                  .file = file(),
                                  .where = c.span_of(file(), where),
                                  .detail = detail,
                                  .site = innermost_call()});
        return flatten_fallen_back_for(loop, as_loop);
    }

    auto const walk = take_walk();
    auto const uint_type = c.prelude_type(builtins::k_uint);
    auto const literal = [&](i64 v) { return add_expr(type, where, flat_int_literal{.value = i32(v)}); };
    auto const op = [&](cc::string_view spelling, flat_expr_id a, flat_expr_id b)
    {
        type_id const types[] = {entry.at(a).type, entry.at(b).type};
        flat_expr_id const operands[] = {a, b};
        return builtin_call(where, c.find_operator(file(), spelling, types), operands);
    };
    auto const ulit = [&](i64 v) { return uint_literal(u32(u64(v)), where); };
    // an int as a uint, its bits kept: a constant as the uint literal of its bits, since a negative one converts to none
    auto const as_uint = [&](flat_expr_id value)
    {
        if (auto const bits = constant_bits(value); bits.has_value())
            return ulit(bits.value());
        return entry.at(value).type == uint_type ? again(value, where) : converted(again(value, where), uint_type, where);
    };
    // `base + Σ index * factor + offset`, a value of the range, where each index is an int from 0 to `most` and every
    // factor and the offset a multiple of the walk's step, so of one sign: the sums from `base` to the value run one way
    // and each is an int, where no product passes an int either.
    // Otherwise the sum is formed in uint, whose arithmetic wraps, and converted, its bits kept.
    // No step of either overflows an int.
    struct term
    {
        flat_expr_id index;
        i64 factor;
        i64 most;
    };
    auto const value_of = [&](flat_expr_id base, std::initializer_list<term> terms, i64 offset)
    {
        auto const constant = constant_int(base);
        auto reach = offset < 0 ? -offset : offset;
        for (auto const& t : terms)
            reach += t.most * (t.factor < 0 ? -t.factor : t.factor);
        auto const folded = (constant.has_value() ? i64(constant.value()) : 0) + offset;
        auto result = flat_expr_id::none;
        // a reversed walk's first value arrives as the bits of an int in a uint, which only uint arithmetic adds to
        auto const is_int_base = entry.at(base).type == type;
        if (is_int_base && reach <= 2147483647 && folded >= -2147483647 - 1 && folded <= 2147483647)
        {
            // the constant parts last: a constant base plus the offset is a value that ran before this one
            result = constant.has_value() ? flat_expr_id::none : again(base, where);
            for (auto const& t : terms)
            {
                if (t.most == 0)
                    continue;
                auto const scaled
                    = t.factor == 1 ? again(t.index, where) : op("*", again(t.index, where), literal(t.factor));
                result = is_valid(result) ? op("+", result, scaled) : scaled;
            }
            if (!is_valid(result))
                return literal(folded);
            return folded == 0 ? result : op("+", result, literal(folded));
        }
        result = constant.has_value() ? flat_expr_id::none : as_uint(base);
        for (auto const& t : terms)
        {
            if (t.most == 0)
                continue;
            auto const scaled = t.factor == 1 ? as_uint(t.index) : op("*", as_uint(t.index), ulit(t.factor));
            result = is_valid(result) ? op("+", result, scaled) : scaled;
        }
        if (!is_valid(result))
            return literal(i64(i32(u32(u64(folded)))));
        if (u32(u64(folded)) != 0)
            result = op("+", result, ulit(folded));
        return converted(result, type, where);
    };

    // each copy binds the variable to a `let` of its own, which a lookup finds as the loop's index
    auto const* const name = ast::is_valid(loop.variable) ? ast().at(loop.variable).node.try_as<ast::name>() : nullptr;
    auto const slot = current()->bound.size();
    if (name != nullptr)
        current()->bound.push_back({.where = {.kind = target_kind::local, .index = i32(id)}});
    auto const bound_before_body = current()->bound.size();
    auto const label = add_label("unrolled");
    auto const is_test_loop = is_test && is_root_frame();
    auto const copies_around = unrolled_copies;
    // `continue` leaves the copy it stands in, and `break` the block around both loops
    auto const write_copy = [&](flat_expr_id value)
    {
        auto const copy = add_label("unrolled_index");
        auto const around = cc::move(block);
        block = {};
        auto variable = local_id::none;
        if (name != nullptr)
        {
            auto const written = c.text_of(file(), name->where);
            variable = add_local(local_kind::let, written, type, written);
            add_stmt(from, flat_let{.local = variable, .value = value});
            current()->bound[slot].local = variable;
        }
        if (is_test_loop && is_valid(variable))
            test_loops.push_back(variable);
        current()->loops.push_back({.loop = label, .continue_block = copy});
        auto const body = flatten_body(loop.body);
        current()->loops.remove_back();
        if (is_test_loop && is_valid(variable))
            test_loops.remove_back();
        current()->bound.resize_down_to(bound_before_body);
        for (auto const s : entry.at(body))
            block.push_back(s);
        auto const statements = add_list(block);
        block = cc::move(around);
        add_stmt(from, flat_block{.label = copy, .body = statements});
    };

    // what `write` adds, as a list of its own
    auto const collected = [&](auto&& write)
    {
        auto const around = cc::move(block);
        block = {};
        write();
        auto const list = add_list(block);
        block = cc::move(around);
        return list;
    };

    // the values run from `start`, `stride` apart: a walk's from its first value, by its step (EVAL-102)
    auto const stride = walk.has_value() ? i64(walk.value().step) : i64(1);
    if (count.has_value() && count.value() / n <= 2147483647)
    {
        // constant bounds: `for k in 0 ..< main` and `for k in 0 ..< rest`, so a derivative walks both back (DIFF-21)
        auto const start = walk.has_value() ? walk.value().start : first;
        auto const main = count.value() / n;
        auto const rest = count.value() % n;
        unrolled_copies = copies;
        auto const written = collected(
            [&]
            {
                auto const index = add_local(local_kind::index, "k", type);
                auto const trip = collected(
                    [&]
                    {
                        for (auto j = i64(0); j < n; ++j)
                            write_copy(value_of(start, {{local_ref(index, where), n * stride, main - 1}}, j * stride));
                    });
                add_stmt(from, flat_for{.label = add_label("trips"),
                                        .index = index,
                                        .first = literal(0),
                                        .end = literal(main),
                                        .body = trip});
                if (rest == 0)
                    return;
                auto const tail_index = add_local(local_kind::index, "k", type);
                auto const tail = collected(
                    [&]
                    {
                        write_copy(value_of(start, {{local_ref(tail_index, where), stride, rest - 1}}, main * n * stride));
                    });
                add_stmt(from, flat_for{.label = add_label("rest"),
                                        .index = tail_index,
                                        .first = literal(0),
                                        .end = literal(rest),
                                        .body = tail});
            });
        unrolled_copies = copies_around;
        add_stmt(from, flat_block{.label = label, .body = written});
        return;
    }

    // bounds that are no constants: both evaluated once, first before end, each held unless it is a constant or an
    // immutable local, and a constant held where the other is one too, so no difference of two constants is folded
    // where it would not fit an int (CHK-312)
    auto const both_constant = low.has_value() && high.has_value();
    // a `..=` range's bounds that the block carries are held in lets of their own, since nothing counts a read of the
    // range where an inlined call writes its argument at its one read (EMIT-180)
    auto const carries_range = is_inclusive && !both_constant && !counts_values;
    auto const held = [&](flat_expr_id value, cc::string_view local_name)
    {
        if (!both_constant && is_substitutable(value) && (!carries_range || constant_int(value).has_value()))
            return value;
        auto const local = add_local(local_kind::temporary, local_name, type);
        add_stmt(from, flat_let{.local = local, .value = value});
        return local_ref(local, where);
    };
    auto const uheld = [&](flat_expr_id value, cc::string_view local_name)
    {
        auto const local = add_local(local_kind::temporary, local_name, uint_type);
        add_stmt(from, flat_let{.local = local, .value = value});
        return local_ref(local, where);
    };
    auto const range_first = held(first, "first");
    auto const range_end = held(end, is_inclusive ? "last" : "end");
    auto const start = walk.has_value() ? walk.value().start : range_first;
    // `..<` runs none where it is empty, so the difference below is its number of values; a `..=` range holds a value
    // (EVAL-101), so it is its number of values less one, and nothing tests it: the block carries it for the checks
    auto checked = cc::optional<counted_range>();
    if (counts_values)
        checked = walked_range;
    else if (carries_range)
        checked = counted_range{.first = again(range_first, where), .last = again(range_end, where)};
    auto const guarded = collected(
        [&]
        {
            // the difference of the two in uint, whose arithmetic wraps: the exact difference of two ordered ints, where
            // the int one would overflow
            auto const is_from_zero = low.has_value() && low.value() == 0 && !both_constant;
            // a walk's count arrives as `0 ..< count`, an int, so the span is that count's bits
            auto const difference = is_from_zero ? as_uint(range_end) : op("-", as_uint(range_end), as_uint(range_first));
            auto const span = uheld(difference, "span");
            auto main = flat_expr_id::none;
            auto rest = flat_expr_id::none;
            if (bound.has_value() || !is_inclusive)
            {
                // `..<` runs `span` values, and `..=` `span + 1`, which a stated bound keeps from passing an int (CHK-528)
                auto values = span;
                if (bound.has_value())
                {
                    type_id const uints[] = {uint_type, uint_type};
                    flat_expr_id const limited[]
                        = {again(span, where), ulit(is_inclusive ? bound.value() - 1 : bound.value())};
                    values = builtin_call(where, prelude_function("min", uints), limited);
                    if (is_inclusive)
                        values = op("+", values, ulit(1));
                    values = uheld(values, "count");
                }
                if (bound.has_value())
                {
                    // at most m values, so both are ints, as the loops' indices they are compared with
                    auto const iheld = [&](flat_expr_id value, cc::string_view local_name)
                    {
                        auto const local = add_local(local_kind::temporary, local_name, type);
                        add_stmt(from, flat_let{.local = local, .value = converted(value, type, where)});
                        return local_ref(local, where);
                    };
                    main = iheld(op("/", again(values, where), ulit(n)), "main");
                    rest = iheld(op("%", again(values, where), ulit(n)), "rest");
                }
                else
                {
                    main = uheld(op("/", again(values, where), ulit(n)), "main");
                    rest = uheld(op("%", again(values, where), ulit(n)), "rest");
                }
            }
            else
            {
                // `span + 1` values without forming it, which for the whole int range does not fit a uint:
                // `tail` is the last trip's share, from 1 to n, so a share of n is one more trip of the main loop
                auto const tail = uheld(op("+", op("%", again(span, where), ulit(n)), ulit(1)), "tail");
                auto const whole = op("/", again(span, where), ulit(n));
                main = uheld(op("+", whole, op("/", again(tail, where), ulit(n))), "main");
                rest = uheld(op("%", again(tail, where), ulit(n)), "rest");
            }
            unrolled_copies = copies;
            auto const loops = collected(
                [&]
                {
                    if (bound.has_value())
                    {
                        // CHK-578 with CHK-528: loops of constant bounds whose bodies start by leaving them once their
                        // trips are run, as EVAL-147 writes a bounded loop, so a derivative walks both back (DIFF-21).
                        // At most m values run, so the index of every value, from 0 to m - 1, is an int.
                        auto const m = i64(bound.value());
                        // a loop over `0 ..< most` that leaves once its `k` reaches `limit`
                        auto const bounded
                            = [&](cc::string_view label_name, flat_expr_id limit, i64 most, auto&& copies_at)
                        {
                            auto const k = add_local(local_kind::index, "k", type);
                            auto const for_label = add_label(label_name);
                            auto const body = collected(
                                [&]
                                {
                                    flat_stmt_id const leave[] = {make_stmt(from, flat_leave{.target = for_label})};
                                    add_stmt(from,
                                             flat_if{.condition = op(">=", local_ref(k, where), again(limit, where)),
                                                     .then_body = add_list(leave)});
                                    copies_at(local_ref(k, where));
                                });
                            add_stmt(from, flat_for{.label = for_label,
                                                    .index = k,
                                                    .first = literal(0),
                                                    .end = literal(most),
                                                    .body = body});
                        };
                        // m / n trips at most, none where m is below n
                        auto const most_trips = m / n;
                        // values left: n - 1 at most, and no more than m
                        auto const most_left = cc::min(i64(n) - 1, m);
                        auto done = literal(0);
                        if (most_trips > 0)
                        {
                            bounded("trips", main, most_trips,
                                    [&](flat_expr_id k)
                                    {
                                        for (auto j = i64(0); j < n; ++j)
                                            write_copy(value_of(start, {{k, n * stride, most_trips - 1}}, j * stride));
                                    });
                            // the index of the first value left, at most m, so an int
                            auto const local = add_local(local_kind::temporary, "done", type);
                            add_stmt(from, flat_let{.local = local, .value = op("*", again(main, where), literal(n))});
                            done = local_ref(local, where);
                        }
                        bounded("rest", rest, most_left,
                                [&](flat_expr_id k)
                                {
                                    write_copy(value_of(
                                        start, {{done, stride, most_trips * n}, {k, stride, most_left - 1}}, 0));
                                });
                        return;
                    }
                    // `at` is the first value of the trip being run, in uint, whose arithmetic wraps: the last trip
                    // steps it past the range's last value, which an int may not hold.
                    // Each loop counts its trips in uint, since n = 2 over the whole int range runs 2^31 of them.
                    auto const at = add_local(local_kind::var, "at", uint_type);
                    add_stmt(from, flat_var{.local = at, .value = as_uint(start)});
                    auto const trips = [&](cc::string_view counter_name, flat_expr_id limit, i64 per_trip)
                    {
                        auto const counter = add_local(local_kind::var, counter_name, uint_type);
                        add_stmt(from, flat_var{.local = counter, .value = ulit(0)});
                        auto const body = collected(
                            [&]
                            {
                                for (auto j = i64(0); j < per_trip; ++j)
                                    write_copy(converted(
                                        j == 0 ? local_ref(at, where) : op("+", local_ref(at, where), ulit(j * stride)),
                                        type, where));
                                add_stmt(from,
                                         flat_assign{.place = local_ref(at, where),
                                                     .value = op("+", local_ref(at, where), ulit(per_trip * stride))});
                                add_stmt(from, flat_assign{.place = local_ref(counter, where),
                                                           .value = op("+", local_ref(counter, where), ulit(1))});
                            });
                        add_stmt(from, flat_while{.label = add_label(counter_name),
                                                  .condition = op("<", local_ref(counter, where), again(limit, where)),
                                                  .body = body});
                    };
                    trips("trip", main, n);
                    trips("left", rest, 1);
                });
            unrolled_copies = copies_around;
            add_stmt(from, flat_block{.label = label,
                                      .body = loops,
                                      .range_first = checked.has_value() ? checked.value().first : flat_expr_id::none,
                                      .range_last = checked.has_value() ? checked.value().last : flat_expr_id::none});
        });
    if (is_inclusive)
    {
        for (auto const s : entry.at(guarded))
            block.push_back(s);
        return;
    }
    auto const runs = op("<", again(range_first, where), again(range_end, where));
    add_stmt(from, flat_if{.condition = runs, .then_body = guarded});
}

auto sgl::check::impl::flattener::is_rolled(ast::stmt_id id) const -> bool
{
    auto const* const a = c.find_attribute(file(), ast().at(id).attributes, "unroll");
    if (a == nullptr)
        return false;
    auto const arguments = ast().at(a->arguments);
    return arguments.size() == 1 && ast::is_valid(arguments[0].value)
        && c.text_of(file(), c.span_of(file(), arguments[0].value)) == "false";
}

auto sgl::check::impl::flattener::is_unrolled(ast::stmt_id id) const -> bool
{
    return c.find_attribute(file(), ast().at(id).attributes, "unroll") != nullptr && !is_rolled(id);
}

auto sgl::check::impl::flattener::unroll_count(ast::stmt_id id) -> cc::optional<i32>
{
    auto const* const a = c.find_attribute(file(), ast().at(id).attributes, "unroll");
    if (a == nullptr || is_rolled(id))
        return {};
    auto const arguments = ast().at(a->arguments);
    if (arguments.size() != 1 || !ast::is_valid(arguments[0].value))
        return {};
    // the check pass refused any count but an int constant of at least 2 (CHK-578)
    auto const n = constant_int(flatten_expr(arguments[0].value));
    if (!n.has_value() || n.value() < 2)
        return {};
    return n;
}

void sgl::check::impl::flattener::flatten_looped_for(origin from,
                                                     ast::stmt_id id,
                                                     ast::for_stmt const& loop,
                                                     flat_expr_id first,
                                                     flat_expr_id end,
                                                     bool is_inclusive,
                                                     bool counts_values)
{
    auto const guard = pending_guard;
    pending_guard = {};
    auto const range = pending_range;
    pending_range = {};
    if (!guard.has_value() && !is_inclusive)
        if (auto const bound = max_iterations_of(id); bound.has_value() && is_valid(first) && is_valid(end))
        {
            if (!constant_int(first).has_value() || !constant_int(end).has_value())
            {
                // a walk's range goes with the loop that counts its values
                pending_range = range;
                return flatten_bounded_for(from, id, loop, first, end, false, bound.value());
            }
            end = within_max_iterations(id, first, end, loop.iterable);
        }
    // a walk's counting loop over `0 ..= end`, `end` read as a `uint`, counts in uint unless `end` is a constant an int
    // holds: its index steps up to `end` and no further (EVAL-102), which an int's step past the largest int would not
    if (counts_values && is_valid(first) && is_valid(end))
        if (auto const known = constant_int(end); !known.has_value() || known.value() < 0)
        {
            auto const uint_type = c.prelude_type(builtins::k_uint);
            first = uint_literal(u32(constant_int(first).value_or(0)), loop.iterable);
            end = known.has_value() ? uint_literal(u32(known.value()), loop.iterable)
                                    : converted(again(end, loop.iterable), uint_type, loop.iterable);
        }
    auto const* const n = ast::is_valid(loop.variable) ? ast().at(loop.variable).node.try_as<ast::name>() : nullptr;
    auto const int_type = is_valid(first) ? entry.at(first).type : type_id::none;
    auto const walk = take_walk();
    auto const written = !walk.has_value() && n != nullptr ? c.text_of(file(), n->where) : cc::string_view();
    auto const index = add_local(local_kind::index,
                                 walk.has_value() ? cc::string_view("k")
                                 : n != nullptr   ? c.text_of(file(), n->where)
                                                  : cc::string_view("i"),
                                 int_type, written);
    current()->bound.push_back({.where = {.kind = target_kind::local, .index = i32(id)},
                                .local = index,
                                .literal = walk.has_value()
                                             ? walked(walk.value(), local_ref(index, loop.iterable), loop.iterable)
                                             : flat_expr_id::none});

    auto const label = add_label("for");
    entry.labels[index_of(label)].is_rolled = is_rolled(id);
    auto const is_test_loop = is_test && is_root_frame();
    if (is_test_loop)
        test_loops.push_back(index);
    current()->loops.push_back({.loop = label});
    auto body = flatten_body(loop.body);
    current()->loops.remove_back();
    if (is_test_loop)
        test_loops.remove_back();
    if (guard.has_value())
    {
        auto const outer = cc::move(block);
        block = {};
        auto const where = loop.iterable;
        flat_stmt_id const leave[] = {make_stmt(from, flat_leave{.target = label})};
        auto const done = add_expr(bool_type(), where, flat_not{.operand = range_continues(guard.value(), index, where)});
        add_stmt(from, flat_if{.condition = done, .then_body = add_list(leave)});
        for (auto const s : entry.at(body))
            block.push_back(s);
        body = add_list(block);
        block = cc::move(outer);
    }
    add_stmt(from, flat_for{.label = label,
                            .index = index,
                            .first = first,
                            .end = end,
                            .body = body,
                            .is_inclusive = is_inclusive,
                            .counts_values = counts_values,
                            .range_first = range.has_value() ? range.value().first : flat_expr_id::none,
                            .range_last = range.has_value() ? range.value().last : flat_expr_id::none});
}

auto sgl::check::impl::flattener::max_iterations_of(ast::stmt_id id) -> cc::optional<i32>
{
    auto const* const a = c.find_attribute(file(), ast().at(id).attributes, "max_iterations");
    if (a == nullptr)
        return {};
    auto const arguments = ast().at(a->arguments);
    if (arguments.size() != 1 || !ast::is_valid(arguments[0].value))
        return {};
    return constant_int(flatten_expr(arguments[0].value));
}

auto sgl::check::impl::flattener::within_max_iterations(ast::stmt_id id,
                                                        flat_expr_id first,
                                                        flat_expr_id end,
                                                        ast::expr_id where) -> flat_expr_id
{
    auto const bound = max_iterations_of(id);
    auto const low = constant_int(first);
    auto const high = constant_int(end);
    if (!bound.has_value() || !low.has_value() || !high.has_value() || i64(high.value()) - low.value() <= bound.value())
        return end;
    return add_expr(entry.at(first).type, where, flat_int_literal{.value = low.value() + bound.value()});
}

void sgl::check::impl::flattener::flatten_bounded_for(origin from,
                                                      ast::stmt_id id,
                                                      ast::for_stmt const& loop,
                                                      flat_expr_id first,
                                                      flat_expr_id end,
                                                      bool is_inclusive,
                                                      i32 bound)
{
    auto const where = loop.iterable;
    auto const type = entry.at(first).type;
    // both bounds once, first before end, as a `for` evaluates them
    auto guard = range_guard{.is_inclusive = is_inclusive};
    if (auto const low = constant_int(first); !low.has_value() || low.value() != 0)
    {
        guard.first = add_local(local_kind::temporary, "first", type);
        add_stmt(from, flat_let{.local = guard.first, .value = first});
        CC_ASSERT(!pending_walk.has_value(), "a walk counts from zero, so only a plain range is mapped here");
        pending_walk = walk_mapping{.start = local_ref(guard.first, where), .step = 1};
    }
    guard.end = add_local(local_kind::temporary, is_inclusive ? "last" : "end", type);
    add_stmt(from, flat_let{.local = guard.end, .value = end});
    pending_guard = guard;
    auto const literal = [&](i32 v) { return add_expr(type, where, flat_int_literal{.value = v}); };
    // EVAL-101: the range's first is not past its last, which the loop carries for the checks alone
    if (is_inclusive && !pending_range.has_value())
        pending_range = counted_range{.first = is_valid(guard.first) ? local_ref(guard.first, where) : literal(0),
                                      .last = local_ref(guard.end, where)};
    flatten_looped_for(from, id, loop, literal(0), literal(bound));
}

auto sgl::check::impl::flattener::range_continues(range_guard const& guard, local_id k, ast::expr_id where) -> flat_expr_id
{
    auto const type = entry.at(k).type;
    type_id const ints[] = {type, type};
    auto const op = [&](cc::string_view spelling, flat_expr_id a, flat_expr_id b)
    {
        flat_expr_id const operands[] = {a, b};
        return builtin_call(where, c.find_operator(file(), spelling, ints), operands);
    };
    auto const literal = [&](i32 v) { return add_expr(type, where, flat_int_literal{.value = v}); };
    auto const value = [&](flat_expr_id offset)
    { return is_valid(guard.first) ? op("+", local_ref(guard.first, where), offset) : offset; };
    if (!guard.is_inclusive)
        return op("<", value(local_ref(k, where)), local_ref(guard.end, where));
    // the first value, then each while the one before was not `last`: the range holds one (EVAL-101), and one up to
    // the largest int computes no value past it
    return add_expr(
        bool_type(), where,
        flat_or{.lhs = op("==", local_ref(k, where), literal(0)),
                .rhs = op("!=", value(op("-", local_ref(k, where), literal(1))), local_ref(guard.end, where))});
}

void sgl::check::impl::flattener::flatten_bounded_while(origin from, ast::while_stmt const& loop, i32 bound)
{
    auto const where = loop.condition;
    auto const type = int_type();
    auto const label = add_label("while");
    auto const k = add_local(local_kind::index, "k", type);
    current()->loops.push_back({.loop = label});
    auto const outer = cc::move(block);
    block = {};
    // the condition is evaluated before every iteration, inside it, so a `continue` reaches it again
    auto const condition = flatten_expr(loop.condition);
    flat_stmt_id const leave[] = {make_stmt(from, flat_leave{.target = label})};
    add_stmt(from, flat_if{.condition = add_expr(bool_type(), where, flat_not{.operand = condition}),
                           .then_body = add_list(leave)});
    auto const inner = flatten_body(loop.body);
    for (auto const s : entry.at(inner))
        block.push_back(s);
    auto const body = add_list(block);
    block = cc::move(outer);
    current()->loops.remove_back();
    auto const literal = [&](i32 v) { return add_expr(type, where, flat_int_literal{.value = v}); };
    add_stmt(from, flat_for{.label = label, .index = k, .first = literal(0), .end = literal(bound), .body = body});
}

void sgl::check::impl::flattener::flatten_inclusive_for(origin from,
                                                        ast::stmt_id id,
                                                        ast::for_stmt const& loop,
                                                        flat_expr_id first,
                                                        flat_expr_id last)
{
    if (!is_valid(first) || !is_valid(last))
    {
        mark_failed();
        return;
    }
    auto const low = constant_int(first);
    auto const high = constant_int(last);
    // CHK-579: constant bounds whose first value is past the last, which no run reaches with any behaviour
    if (low.has_value() && high.has_value() && low.value() > high.value())
    {
        unroll_reports.push_back({.kind = diagnostic_kind::empty_inclusive_range,
                                  .file = file(),
                                  .where = c.span_of(file(), loop.iterable),
                                  .detail = cc::format("a for over `first ..= last` takes each int from first to last, "
                                                       "so first must not be past last, and {} is past {}",
                                                       low.value(), high.value()),
                                  .site = innermost_call()});
        mark_failed();
        meets_error = true;
        return;
    }
    auto const type = entry.at(first).type;
    auto const count = unroll_count(id);
    // constant bounds, the last below the largest int, are the `..<` range one past it, as @unroll writes it
    if (high.has_value() && high.value() < 2147483647 && low.has_value())
    {
        auto const end = add_expr(type, loop.iterable, flat_int_literal{.value = high.value() + 1});
        if (count.has_value())
            return flatten_partial_for(from, id, loop, first, end, false, count.value(),
                                       [&] { flatten_looped_for(from, id, loop, first, end); });
        if (is_unrolled(id))
            return flatten_unrolled_for(from, id, loop, first, end);
        return flatten_looped_for(from, id, loop, first, end);
    }
    if (count.has_value())
        return flatten_partial_for(from, id, loop, first, last, true, count.value(),
                                   [&] { flatten_inclusive_loop(from, id, loop, first, last); });
    flatten_inclusive_loop(from, id, loop, first, last);
}

void sgl::check::impl::flattener::flatten_inclusive_loop(origin from,
                                                         ast::stmt_id id,
                                                         ast::for_stmt const& loop,
                                                         flat_expr_id first,
                                                         flat_expr_id last)
{
    auto const low = constant_int(first);
    auto const high = constant_int(last);
    auto const type = entry.at(first).type;
    auto const literal = [&](i32 v) { return add_expr(type, loop.iterable, flat_int_literal{.value = v}); };
    if (is_unrolled(id) && !unroll_count(id).has_value())
    {
        // CHK-389: a bound that is no constant is refused, or inside a loop that fell back, is the loop
        if (!low.has_value() || !high.has_value())
            return flatten_unrolled_for(from, id, loop, first, last, true);
        // up to the largest int, as the values of a walk from `first`, which no `last + 1` needs
        if (auto const values = i64(high.value()) - i64(low.value()) + 1; values <= 2147483647)
        {
            pending_walk = walk_mapping{.start = first, .step = 1};
            return flatten_unrolled_for(from, id, loop, literal(0), literal(i32(values)));
        }
        return fall_back_inclusive(from, id, loop, first, last, false, "range");
    }
    if (auto const bound = max_iterations_of(id); bound.has_value())
        return flatten_bounded_for(from, id, loop, first, last, true, bound.value());
    flatten_looped_for(from, id, loop, first, last, true);
}

auto sgl::check::impl::flattener::take_walk() -> cc::optional<walk_mapping>
{
    auto const walk = pending_walk;
    pending_walk = {};
    return walk;
}

auto sgl::check::impl::flattener::constant_bits(flat_expr_id value) const -> cc::optional<u32>
{
    if (!is_valid(value) || !is_constant(c.out, entry, value))
        return {};
    auto const o = evaluate_constant(c.out, entry, value);
    if (o.status != run_status::ok || o.result.leaves.size() != 1)
        return {};
    auto const& leaf = o.result.leaves[0];
    if (leaf.kind == value_kind::scalar_int)
        return u32(leaf.as_int());
    if (leaf.kind == value_kind::scalar_uint)
        return leaf.bits;
    return {};
}

auto sgl::check::impl::flattener::walked(walk_mapping const& walk, flat_expr_id k, ast::expr_id where) -> flat_expr_id
{
    auto const type = int_type();
    auto const uint_type = c.prelude_type(builtins::k_uint);
    auto const literal = [&](i32 v) { return add_expr(type, where, flat_int_literal{.value = v}); };
    // the value modulo 2^32 is exact, since every value a walk takes is an int (EVAL-102)
    if (auto const start = constant_bits(walk.start), index = constant_bits(k); start.has_value() && index.has_value())
        return literal(i32(start.value() + index.value() * u32(u64(walk.step))));
    auto const op = [&](cc::string_view spelling, flat_expr_id a, flat_expr_id b)
    {
        type_id const types[] = {entry.at(a).type, entry.at(b).type};
        flat_expr_id const operands[] = {a, b};
        return builtin_call(where, c.find_operator(file(), spelling, types), operands);
    };
    auto const step = walk.step;
    if (entry.at(walk.start).type == type && entry.at(k).type == type)
    {
        // in int where no step can overflow: `start ± k` is a value of the walk, and so is `k * step` where the walk
        // starts at a constant on the side of zero it moves away from
        auto const start = constant_int(walk.start);
        auto const is_safe = step == 1 || step == -1
                          || (start.has_value() && step <= 2147483647 && step >= -2147483647
                              && ((start.value() >= 0 && step > 0) || (start.value() <= 0 && step < 0)));
        if (is_safe)
        {
            auto const is_zero = start.has_value() && start.value() == 0;
            if (step == -1)
                return op("-", is_zero ? literal(0) : again(walk.start, where), again(k, where));
            auto const scaled = step == 1 ? again(k, where) : op("*", again(k, where), literal(i32(step)));
            return is_zero ? scaled : op("+", again(walk.start, where), scaled);
        }
    }
    // in uint, whose wrapping keeps the bits of every value the walk takes, converted back to int
    auto const as_uint = [&](flat_expr_id value)
    {
        if (auto const bits = constant_bits(value); bits.has_value())
            return uint_literal(bits.value(), where);
        if (entry.at(value).type == uint_type)
            return again(value, where);
        return converted(again(value, where), uint_type, where);
    };
    auto const magnitude = u32(u64(step < 0 ? -step : step));
    auto const index = as_uint(k);
    auto const scaled = magnitude == 1 ? index : op("*", index, uint_literal(magnitude, where));
    auto const start = constant_bits(walk.start);
    auto const sum = start.has_value() && start.value() == 0 && step > 0
                       ? scaled
                       : op(step < 0 ? "-" : "+", as_uint(walk.start), scaled);
    return converted(sum, type, where);
}

void sgl::check::impl::flattener::flatten_walked_for(origin from,
                                                     ast::stmt_id id,
                                                     ast::for_stmt const& loop,
                                                     checker::range_walk const& walk)
{
    auto const& r = *walk.range;
    auto first = flatten_expr(r.first);
    auto last = flatten_expr(r.last);
    if (!is_valid(first) || !is_valid(last))
    {
        mark_failed();
        return;
    }
    auto const where = loop.iterable;
    auto const type = entry.at(first).type;
    auto const uint_type = c.prelude_type(builtins::k_uint);
    auto const literal = [&](i32 v) { return add_expr(type, where, flat_int_literal{.value = v}); };
    auto const ulit = [&](u32 v) { return uint_literal(v, where); };
    // a part that is no constant is held in a local, so the bounds are evaluated once and in order
    auto const held = [&](flat_expr_id value, cc::string_view name)
    {
        if (constant_bits(value).has_value())
            return value;
        auto const local = add_local(local_kind::temporary, name, entry.at(value).type);
        add_stmt(from, flat_let{.local = local, .value = value});
        return local_ref(local, where);
    };
    // uint arithmetic, folded where both operands are constants
    auto const uop = [&](cc::string_view spelling, flat_expr_id a, flat_expr_id b)
    {
        auto const x = constant_bits(a);
        auto const y = constant_bits(b);
        if (x.has_value() && y.has_value())
        {
            auto const l = x.value();
            auto const m = y.value();
            return ulit(spelling == "+" ? l + m : spelling == "-" ? l - m : spelling == "*" ? l * m : l / m);
        }
        type_id const uints[] = {uint_type, uint_type};
        flat_expr_id const operands[] = {a, b};
        return builtin_call(where, c.find_operator(file(), spelling, uints), operands);
    };
    // the bits of an int, which uint arithmetic wraps exactly
    auto const as_uint = [&](flat_expr_id value)
    {
        if (auto const bits = constant_bits(value); bits.has_value())
            return ulit(bits.value());
        return converted(again(value, where), uint_type, where);
    };
    first = held(first, "first");
    last = held(last, "last");
    auto const is_inclusive = sgl::is_valid(r.op) && c.text_of(file(), c.file_of(file()).at(r.op).where) == "..=";
    // a walk over `..=` holds a value (EVAL-101), so it counts by the index of its last value, untested
    if (is_inclusive)
        return flatten_inclusive_walk(from, id, loop, walk, first, last);

    // the step's magnitude is every `by` multiplied, held at 2^32, past which a walk takes one value at most;
    // a `.reversed` is a step of 0 in `steps`
    auto magnitude = i64(1);
    auto reversals = 0;
    auto steps = cc::vector<i64>();
    for (auto const s : walk.steps)
    {
        if (!ast::is_valid(s))
        {
            ++reversals;
            steps.push_back(0);
            continue;
        }
        auto const by = constant_int(flatten_expr(s));
        if (!by.has_value() || by.value() < 1)
        {
            mark_failed();
            return;
        }
        magnitude = cc::min(magnitude * by.value(), i64(1) << 32);
        steps.push_back(by.value());
    }
    auto const bound = max_iterations_of(id);
    auto const count_of_unroll = unroll_count(id);

    // a step of 1 is the range's own `for`: in order as it is, and in reverse as `first + last - 1 - k`, which runs
    // `k` over the range; a stated bound over bounds that are no constants maps `k` itself (CHK-528), and `@unroll(n)`
    // steps its copies from the first value, so a reverse walk under either is counted below
    if (magnitude == 1 && (reversals % 2 == 0 || (!bound.has_value() && !count_of_unroll.has_value())))
    {
        if (reversals % 2 == 1)
            pending_walk
                = walk_mapping{.start = held(uop("-", uop("+", as_uint(first), as_uint(last)), ulit(1)), "start"),
                               .step = -1};
        if (count_of_unroll.has_value())
            return flatten_partial_for(from, id, loop, first, last, false, count_of_unroll.value(),
                                       [&] { flatten_looped_for(from, id, loop, first, last); });
        if (is_unrolled(id))
            return flatten_unrolled_for(from, id, loop, first, last);
        return flatten_looped_for(from, id, loop, first, last);
    }

    // `span` is the number of values less one, `last - first - 1` in uint, where the int difference would overflow,
    // and means something only where the range holds a value: a `..<` range is tested on its signed bounds below
    auto const low = constant_int(first);
    auto const high = constant_int(last);
    auto ordered = cc::optional<bool>();
    if (low.has_value() && high.has_value())
        ordered = low.value() < high.value();
    auto span = low.has_value() ? uop("-", as_uint(last), ulit(u32(low.value()) + 1))
                                : uop("-", uop("-", as_uint(last), as_uint(first)), ulit(1));
    span = held(span, "span");
    auto start = first;
    auto step = i64(1);
    for (auto const s : steps)
    {
        if (s == 0)
        {
            // the last value first: `start + span * step`, in uint
            auto const magnitude_bits = u32(u64(step < 0 ? -step : step));
            auto const moved
                = magnitude_bits == 1 ? again(span, where) : uop("*", again(span, where), ulit(magnitude_bits));
            start = held(uop(step < 0 ? "-" : "+",
                             entry.at(start).type == uint_type ? again(start, where) : as_uint(start), moved),
                         "start");
            step = -step;
            continue;
        }
        // as many values as a step of `by` reaches, rounded up: `span / by` past the first
        if (s > 1)
            span = held(uop("/", again(span, where), ulit(u32(s))), "span");
        step = step < 0 ? cc::max(step * s, -(i64(1) << 32)) : cc::min(step * s, i64(1) << 32);
    }
    pending_walk = walk_mapping{.start = start, .step = step};

    // CHK-578 without a stated bound: the walk's values are `0 ..= span`, its counting range read as a `uint` as a
    // `..=` walk's is, which runs only where the `..<` range holds a value
    if (count_of_unroll.has_value() && !bound.has_value() && (!ordered.has_value() || ordered.value()))
    {
        auto const known = constant_bits(span);
        auto const index_of_last = known.has_value() ? literal(i32(known.value()))
                                                     : call_named("reinterpret_as_int", again(span, where), where);
        auto const as_loop = [&] { flatten_looped_for(from, id, loop, literal(0), index_of_last, true, true); };
        if (ordered.has_value())
            return flatten_partial_for(from, id, loop, literal(0), index_of_last, true, count_of_unroll.value(),
                                       as_loop, true);
        auto const outer = cc::move(block);
        block = {};
        flatten_partial_for(from, id, loop, literal(0), index_of_last, true, count_of_unroll.value(), as_loop, true);
        auto const runs = add_list(block);
        block = cc::move(outer);
        add_stmt(from,
                 flat_if{.condition = compared("<", again(first, where), again(last, where), where), .then_body = runs});
        return;
    }

    // the number of values, none where the range is empty; `@max_iterations(n)` holds it to n, as `min(span, n - 1) + 1`
    // so a range of 2^32 values counts too, and an int holds it then
    auto values = uop("+", again(span, where), ulit(1));
    if (bound.has_value())
    {
        type_id const uints[] = {uint_type, uint_type};
        flat_expr_id const limited[] = {again(span, where), ulit(u32(bound.value() - 1))};
        auto const least = constant_bits(span).has_value()
                             ? ulit(cc::min(constant_bits(span).value(), u32(bound.value() - 1)))
                             : builtin_call(where, prelude_function("min", uints), limited);
        values = uop("+", least, ulit(1));
    }
    auto count = flat_expr_id::none;
    if (ordered.has_value())
        count = ordered.value() ? values : ulit(0);
    else
    {
        auto const holds = compared("<", again(first, where), again(last, where), where);
        type_id const types[] = {entry.at(holds).type, uint_type, uint_type};
        flat_expr_id const arguments[] = {holds, values, ulit(0)};
        count = builtin_call(where, prelude_function("select", types), arguments);
    }
    // an int counts where `count` is a constant it holds, or where a stated bound holds it
    if (auto const bits = constant_bits(count); bits.has_value() && bits.value() <= 2147483647u)
        count = literal(i32(bits.value()));
    else if (bound.has_value())
        count = converted(count, type, where);
    count = held(count, "count");
    auto const zero = entry.at(count).type == type ? literal(0) : ulit(0);
    if (count_of_unroll.has_value() && entry.at(count).type == type)
        return flatten_partial_for(from, id, loop, zero, count, false, count_of_unroll.value(),
                                   [&] { flatten_looped_for(from, id, loop, zero, count); });
    if (is_unrolled(id) && entry.at(count).type == uint_type && constant_bits(count).has_value())
    {
        // a constant count no int holds is far past the copy limit (CHK-389)
        unroll_reports.push_back({.kind = diagnostic_kind::unroll_too_long,
                                  .file = file(),
                                  .where = c.span_of(file(), where),
                                  .detail = cc::format("an unrolled for writes its body at most {} times, and this "
                                                       "walk takes {}, so it is written as a loop",
                                                       k_max_unrolled, constant_bits(count).value()),
                                  .site = innermost_call()});
        return flatten_fallen_back_for(loop, [&] { flatten_looped_for(from, id, loop, zero, count); });
    }
    if (is_unrolled(id))
        return flatten_unrolled_for(from, id, loop, zero, count);
    flatten_looped_for(from, id, loop, zero, count);
}

void sgl::check::impl::flattener::flatten_inclusive_walk(origin from,
                                                         ast::stmt_id id,
                                                         ast::for_stmt const& loop,
                                                         checker::range_walk const& walk,
                                                         flat_expr_id first,
                                                         flat_expr_id last)
{
    auto const where = loop.iterable;
    auto const type = entry.at(first).type;
    auto const literal = [&](i32 v) { return add_expr(type, where, flat_int_literal{.value = v}); };
    auto const held = [&](flat_expr_id value, cc::string_view name)
    {
        if (constant_int(value).has_value())
            return value;
        auto const local = add_local(local_kind::temporary, name, type);
        add_stmt(from, flat_let{.local = local, .value = value});
        return local_ref(local, where);
    };
    auto const uint_type = c.prelude_type(builtins::k_uint);
    // `a op b` of two ints computed in uint, whose arithmetic wraps, and its bits read back as an int: the span and the
    // start below are exact modulo 2^32, where the int difference of bounds far apart would overflow
    auto const op = [&](cc::string_view spelling, flat_expr_id a, flat_expr_id b)
    {
        auto const x = constant_int(a);
        auto const y = constant_int(b);
        if (x.has_value() && y.has_value())
        {
            auto const l = u32(x.value());
            auto const m = u32(y.value());
            return literal(i32(spelling == "+" ? l + m : spelling == "-" ? l - m : l * m));
        }
        auto const as_uint = [&](flat_expr_id v)
        {
            auto const k = constant_int(v);
            return k.has_value() ? uint_literal(u32(k.value()), where) : converted(v, uint_type, where);
        };
        type_id const uints[] = {uint_type, uint_type};
        flat_expr_id const operands[] = {as_uint(a), as_uint(b)};
        return call_named("reinterpret_as_int", builtin_call(where, c.find_operator(file(), spelling, uints), operands),
                          where);
    };
    auto const low = constant_int(first);
    auto const high = constant_int(last);
    // CHK-579: a walk of constant bounds whose first is past the last
    if (low.has_value() && high.has_value() && low.value() > high.value())
    {
        unroll_reports.push_back({.kind = diagnostic_kind::empty_inclusive_range,
                                  .file = file(),
                                  .where = c.span_of(file(), where),
                                  .detail = cc::format("a walk of `first ..= last` takes its values from first to "
                                                       "last, "
                                                       "so first must not be past last, and {} is past {}",
                                                       low.value(), high.value()),
                                  .site = innermost_call()});
        mark_failed();
        meets_error = true;
        return;
    }
    // The range holds a value (EVAL-101), so the walk is counted by the index of its last value, which needs no value
    // past `last`, no rounding up, and no test of an empty range: `last - first`, a step of `by` dividing it.
    auto span = held(op("-", again(last, where), again(first, where)), "span");
    auto start = first;
    // the step, held at 2^32 in either direction, past which the span divides to none
    auto step = i64(1);
    for (auto const s : walk.steps)
    {
        if (!ast::is_valid(s))
        {
            // the last value first: `start + span * step`, of the step's bits
            start = held(op("+", again(start, where), op("*", again(span, where), literal(i32(u32(u64(step)))))), "star"
                                                                                                                  "t");
            step = -step;
            continue;
        }
        auto const by = constant_int(flatten_expr(s));
        if (!by.has_value() || by.value() < 1)
        {
            mark_failed();
            return;
        }
        // the span is a `uint`, up to 2^32 - 1, so it is divided as one; the quotient of a step of 2 or more fits an int
        if (by.value() > 1)
        {
            if (auto const known = constant_int(span); known.has_value())
                span = literal(i32(u32(known.value()) / u32(by.value())));
            else
                span = held(call_named("reinterpret_as_int",
                                       compared("/", converted(again(span, where), uint_type, where),
                                                uint_literal(u32(by.value()), where), where),
                                       where),
                            "span");
        }
        step = step < 0 ? cc::max(step * by.value(), -(i64(1) << 32)) : cc::min(step * by.value(), i64(1) << 32);
    }
    pending_walk = walk_mapping{.start = start, .step = step};
    // the range goes with the loop for the checks alone, which no target writes; constant bounds were judged above
    auto const range = counted_range{.first = again(first, where), .last = again(last, where)};
    auto const is_checked = !low.has_value() || !high.has_value();
    if (auto const n = unroll_count(id); n.has_value())
    {
        // CHK-578: `@unroll(n)`'s loops over the walk's counting range, or the loop it is without the attribute
        auto const as_loop = [&]
        {
            pending_range = is_checked ? cc::optional<counted_range>(range) : cc::optional<counted_range>();
            if (auto const bound = max_iterations_of(id); bound.has_value())
                return flatten_bounded_for(from, id, loop, literal(0), span, true, bound.value());
            flatten_looped_for(from, id, loop, literal(0), span, true, true);
        };
        pending_range = is_checked ? cc::optional<counted_range>(range) : cc::optional<counted_range>();
        return flatten_partial_for(from, id, loop, literal(0), span, true, n.value(), as_loop, true);
    }
    if (is_unrolled(id))
    {
        auto const known = constant_int(span);
        if (!known.has_value())
        {
            pending_range = range;
            return flatten_unrolled_for(from, id, loop, literal(0), span, true, true);
        }
        // past the largest int as an int, the values are more than any unrolled loop writes
        if (known.value() < 0 || known.value() == 2147483647)
        {
            return fall_back_inclusive(from, id, loop, literal(0), span, true, "walk");
        }
        return flatten_unrolled_for(from, id, loop, literal(0), literal(known.value() + 1));
    }
    if (auto const bound = max_iterations_of(id); bound.has_value())
    {
        // the bounded loop's own test, which takes the values up to the span read as a `uint`
        pending_range = range;
        return flatten_bounded_for(from, id, loop, literal(0), span, true, bound.value());
    }
    if (is_checked)
        pending_range = range;
    flatten_looped_for(from, id, loop, literal(0), span, true, true);
}

void sgl::check::impl::flattener::fall_back_inclusive(origin from,
                                                      ast::stmt_id id,
                                                      ast::for_stmt const& loop,
                                                      flat_expr_id first,
                                                      flat_expr_id last,
                                                      bool counts_values,
                                                      cc::string_view what)
{
    unroll_reports.push_back({.kind = diagnostic_kind::unroll_too_long,
                              .file = file(),
                              .where = c.span_of(file(), loop.iterable),
                              .detail = cc::format("an unrolled for writes its body at most {} times, and this {} "
                                                   "takes "
                                                   "more values than an int counts, so it is written as a loop",
                                                   k_max_unrolled, what),
                              .site = innermost_call()});
    flatten_fallen_back_for(loop, [&] { flatten_looped_for(from, id, loop, first, last, true, counts_values); });
}

void sgl::check::impl::flattener::flatten_for(origin from, ast::stmt_id id, ast::for_stmt const& loop)
{
    // CHK-555: a loop over a query's candidates is the trace's two forms
    if (c.is_candidates(file(), loop.iterable))
        return flatten_candidate_loop(from, id, loop);
    auto const walk = ast::is_valid(loop.iterable) ? c.range_walk_of(file(), loop.iterable) : checker::range_walk();
    auto const* const r = walk.range;
    if (r == nullptr)
    {
        mark_failed();
        return;
    }
    if (!walk.steps.empty())
        return flatten_walked_for(from, id, loop, walk);
    auto const first = flatten_expr(r->first);
    auto const end = flatten_expr(r->last);
    if (sgl::is_valid(r->op) && c.text_of(file(), c.file_of(file()).at(r->op).where) == "..=")
        return flatten_inclusive_for(from, id, loop, first, end);
    if (auto const n = unroll_count(id); n.has_value())
        return flatten_partial_for(from, id, loop, first, end, false, n.value(),
                                   [&] { flatten_looped_for(from, id, loop, first, end); });
    if (is_unrolled(id))
        return flatten_unrolled_for(from, id, loop, first, end);
    flatten_looped_for(from, id, loop, first, end);
}

void sgl::check::impl::flattener::flatten_stmt(ast::stmt_id id)
{
    auto const& s = ast().at(id);
    auto const from = origin{.file = file(), .stmt = id};
    auto const at = cursor_scope(*this, from);
    if (auto const* const let = s.node.try_as<ast::let_stmt>())
    {
        // CHK-553: a query's `let` writes its arguments, and the name stands for the query
        if (auto const type = ast::is_valid(let->value) ? tables().type_at(let->value) : type_id::none;
            type != type_id::none && type != checked_module::error_type && c.out.at(type).kind == type_kind::trace_query
            && !let->is_mut && tables().target_at(let->value).kind == target_kind::overload)
            return flatten_query_let(from, id, *let);
        auto const is_discarded = ast::is_valid(let->pattern) && ast().at(let->pattern).node.is<ast::wildcard>();
        // CHK-536: a let of a resource names it as a parameter would, so no local holds it, and `let _` evaluates
        // the index of the element it would name
        if (auto const type = ast::is_valid(let->value) ? tables().type_at(let->value) : type_id::none;
            !let->is_mut && type != type_id::none && is_resource(c.out.at(type).kind))
        {
            auto const stand_in = resource_stand_in(flatten_expr(let->value));
            if (!is_valid(stand_in))
            {
                mark_failed();
                return;
            }
            if (!is_discarded)
                current()->bound.push_back({.where = {.kind = target_kind::local, .index = i32(id)}, .literal = stand_in});
            return;
        }
        // CHK-55: `let _ = v` is `v` as a statement of its own
        if (is_discarded && ast::is_valid(let->value))
            return flatten_expr_stmt(from, let->value);
        auto const* const name = ast::is_valid(let->pattern) ? ast().at(let->pattern).node.try_as<ast::name>() : nullptr;
        if (name == nullptr)
        {
            mark_failed();
            return;
        }
        // minted ahead of its value, so the name the program wrote is its own and a callee inlined there mints past it
        auto const local = add_local(let->is_mut ? local_kind::var : local_kind::let, c.text_of(file(), name->where),
                                     tables().type_at(let->pattern), c.text_of(file(), name->where));
        // CHK-538: what the let states of the array it holds
        entry.locals[index_of(local)].indexing = c.indexing_of(file(), c.find_attribute(file(), s.attributes, "indexed"));
        // CHK-341: a `let mut` of `undefined()` is that local, with nothing to copy
        auto const is_undefined
            = ast::is_valid(let->value) && tables().target_at(let->value).kind == target_kind::undefined_value;
        entry.locals[index_of(local)].is_undefined = is_undefined;
        // CHK-55: a `let mut` without a value holds nothing until it is assigned, which judge_assignments holds to
        auto const value = !is_undefined && (ast::is_valid(let->value) || !let->is_mut) ? flatten_expr(let->value)
                                                                                        : flat_expr_id::none;
        current()->bound.push_back({.where = {.kind = target_kind::local, .index = i32(id)}, .local = local});
        if (let->is_mut)
            add_stmt(from, flat_var{.local = local, .value = value});
        else
            add_stmt(from, flat_let{.local = local, .value = value});
        return;
    }
    if (auto const* const assign = s.node.try_as<ast::assign_stmt>())
        return flatten_assign(from, *assign);
    if (auto const* const chain = s.node.try_as<ast::if_stmt>())
        return flatten_if(from, ast().at(chain->branches), chain->is_const);
    if (auto const* const loop = s.node.try_as<ast::for_stmt>())
        return flatten_for(from, id, *loop);
    if (auto const* const loop = s.node.try_as<ast::while_stmt>())
    {
        if (auto const bound = max_iterations_of(id); bound.has_value())
            return flatten_bounded_while(from, *loop, bound.value());
        auto const label = add_label("while");
        auto const condition = flatten_expr(loop->condition);
        current()->loops.push_back({.loop = label});
        auto const body = flatten_body(loop->body);
        current()->loops.remove_back();
        return add_stmt(from, flat_while{.label = label, .condition = condition, .body = body});
    }
    // CHK-420: a scope's locals are minted apart already, so its statements join the block it stands in
    if (auto const* const scoped = s.node.try_as<ast::scope_stmt>())
    {
        for (auto const stmt : ast().at(scoped->body.statements))
        {
            if (unrolled_depth > 0 && !block.empty() && certain_exit(block.back()).has_value())
                break;
            flatten_stmt(stmt);
        }
        return;
    }
    if (auto const* const print = s.node.try_as<ast::print_stmt>())
    {
        auto const* const literal = ast().at(print->message).node.try_as<ast::literal>();
        if (literal == nullptr || literal->kind != ast::literal_kind::quoted)
        {
            auto const value = flatten_expr(print->message);
            return add_stmt(from, flat_print{.values = add_list(cc::span<flat_expr_id const>(&value, 1))});
        }
        auto const message = add_message(print->message);
        return add_stmt(from, flat_print{.message = message, .values = flatten_message_values(print->message)});
    }
    // A test in a function body never runs where it stands (CHK-224), and a `require` and a `const` are no code.
    if (auto const* const d = s.node.try_as<ast::decl_stmt>();
        d != nullptr && ast::is_valid(d->declaration)
        && (ast().at(d->declaration).node.is<ast::test_decl>() || ast().at(d->declaration).node.is<ast::require_decl>()
            || ast().at(d->declaration).node.is<ast::const_decl>()))
        return;
    if (auto const* const a = s.node.try_as<ast::assert_stmt>())
        return flatten_check(from, a->condition, true, a->message);
    // CHK-427: a body in a target's own text is a call the emitter writes as that text
    if (c.tagged_text_token(file(), id) >= 0)
        return flatten_target_text(from, id);

    auto const* const e = s.node.try_as<ast::expr_stmt>();
    if (e == nullptr || !ast::is_valid(e->value))
    {
        mark_failed();
        return;
    }
    flatten_expr_stmt(from, e->value);
}

void sgl::check::impl::flattener::flatten_expr_stmt(origin from, ast::expr_id value)
{
    auto const& x = ast().at(value);
    auto const& loops = current()->loops;
    if (auto const* const r = x.node.try_as<ast::return_expr>())
        return flatten_return(from, r->value);
    if (auto const* const b = x.node.try_as<ast::break_expr>())
    {
        if (loops.empty())
        {
            mark_failed();
            return;
        }
        if (!ast::is_valid(b->value))
        {
            auto const target = loops.back().loop;
            abort_crossed(from, target);
            return add_stmt(from, flat_leave{.target = target});
        }
        // by value: flattening the value may open a loop of its own
        auto const target = loops.back().value_block;
        is_failed = is_failed || !is_valid(target);
        auto value = flatten_expr(b->value);
        abort_crossed(from, target, &value);
        return add_stmt(from, flat_leave{.target = target, .value = value});
    }
    if (x.node.is<ast::discard_expr>())
    {
        // CHK-277: only a pixel entry point may reach it, which is known once the whole body is inlined
        discards.push_back({.file = file(), .expr = value});
        return add_stmt(from, flat_discard{});
    }
    if (x.node.is<ast::continue_expr>())
    {
        if (loops.empty())
        {
            mark_failed();
            return;
        }
        if (is_valid(loops.back().continue_block))
        {
            abort_crossed(from, loops.back().continue_block);
            return add_stmt(from, flat_leave{.target = loops.back().continue_block});
        }
        abort_crossed(from, loops.back().loop);
        return add_stmt(from, flat_continue{.target = loops.back().loop});
    }
    if (auto const* const loop = x.node.try_as<ast::loop_expr>())
    {
        auto const label = add_label("loop");
        current()->loops.push_back({.loop = label});
        auto const body = flatten_body(loop->body);
        current()->loops.remove_back();
        return add_stmt(from, flat_loop{.label = label, .body = body});
    }
    if (auto const* const y = x.node.try_as<ast::yield_expr>())
    {
        auto const& blocks = current()->value_blocks;
        if (blocks.empty())
        {
            mark_failed();
            return;
        }
        // by value: flattening the value may open a value block of its own
        auto const target = blocks.back();
        auto value = flatten_expr(y->value);
        abort_crossed(from, target, &value);
        return add_stmt(from, flat_leave{.target = target, .value = value});
    }
    if (auto const* const c = x.node.try_as<ast::case_expr>())
        return add_stmt(from, flatten_case_parts(*c, label_id::none));
    if (auto const* const i = x.node.try_as<ast::if_expr>())
        return flatten_if_branches(from, ast().at(i->branches), label_id::none);

    // CHK-225: a line of type bool of the test's own body is a check.
    if (is_test && is_root_frame() && tables().type_at(value) == bool_type())
        return flatten_check(from, value, false);

    // What is left is a call, and one that returns `void` is a block that is a statement.
    // A line that is no call computes nothing, which the check pass reported; it is evaluated and dropped.
    auto const* const call = x.node.try_as<ast::call>();
    if (call == nullptr)
        return add_stmt(from, flat_eval{.value = flatten_expr(value)});
    auto const& where = tables().target_at(value);
    auto const record = tables().call_at(value);
    if (where.kind == target_kind::overload && record >= 0 && is_inlined(where.symbol)
        && tables().type_at(value) == checked_module::void_type)
    {
        auto const& r = c.out.call_records[record];
        if (is_diff_call(where.symbol))
        {
            auto const derived = flatten_diff(value, checked_module::void_type, r);
            if (!is_valid(derived))
                return;
            auto const b = entry.at(derived).node.as<flat_block>();
            return add_stmt(from, flat_block{.label = b.label, .body = b.body});
        }
        auto const values = flatten_written(c.out.at(r.written));
        // a function argument is handed over as a closure, and a generic callee takes its type arguments
        auto const handed = written_closures;
        auto const inlined
            = inline_bound(value, where.symbol, values, c.out.at(r.slots), handed, c.out.at(r.type_arguments));
        return add_stmt(from, flat_block{.label = inlined.label, .body = inlined.body});
    }
    // CHK-319: a call through a parameter of function type that gives `void` is the block it inlines, a statement
    if (record >= 0 && !is_valid(c.out.call_records[record].callee)
        && tables().type_at(value) == checked_module::void_type)
    {
        auto const inlined = flatten_expr(value);
        if (!is_valid(inlined))
            return;
        if (auto const* const b = entry.at(inlined).node.try_as<flat_block>())
        {
            auto const block = *b;
            return add_stmt(from, flat_block{.label = block.label, .body = block.body});
        }
        return add_stmt(from, flat_eval{.value = inlined});
    }
    // Any other call has a value, which is evaluated where it stands and dropped.
    auto const outer_discarded = discarded_call;
    discarded_call = value;
    auto const dropped = flatten_expr(value);
    discarded_call = outer_discarded;
    add_stmt(from, flat_eval{.value = dropped});
}

void sgl::check::impl::flattener::flatten_target_text(origin from, ast::stmt_id stmt)
{
    // the run's first statement stands for all of it, one alternative per language
    auto const language = compiled_for().language;
    auto chosen = -1;
    auto function = symbol_id::none;
    for (auto i = isize(0); i < c.out.target_texts.size(); ++i)
    {
        auto const& t = c.out.target_texts[i];
        if (t.file != file() || t.first != stmt)
            continue;
        function = t.function;
        // a description writes no text, and a body's footprint is its parameters' whichever language it is in
        if (t.language == language || (language == shading_language::sgl && !is_test && chosen < 0))
            chosen = i32(i);
    }
    if (!is_valid(function))
        return;

    auto const literal = ast().at(stmt).node.as<ast::expr_stmt>().value;
    auto const& name = c.out.at(function).name;
    if (chosen < 0)
    {
        auto const detail = language == shading_language::sgl
                              ? cc::format("a test reaches {}, whose body is a target's own text, which no "
                                           "interpreter runs",
                                           name)
                              : cc::format("{} has no body in {}, the language this compile writes", name,
                                           k_shading_language_names[isize(language)]);
        unroll_reports.push_back({.kind = diagnostic_kind::invalid_target_text,
                                  .file = file(),
                                  .where = c.span_of(file(), stmt),
                                  .detail = detail,
                                  .site = innermost_call()});
        mark_failed();
        meets_error = true;
        return;
    }

    // every parameter in order, as the footprint reads a call's arguments against its callee's parameters
    auto arguments = cc::vector<flat_expr_id>();
    for (auto const& p : c.out.at(c.out.functions[c.out.at(function).info].parameters))
    {
        auto const where = target{.kind = target_kind::parameter, .index = i32(p.field)};
        auto value = flat_expr_id::none;
        for (auto const& b : current()->bound)
            if (b.where == where && is_valid(b.literal))
                value = again(b.literal, literal);
            else if (b.where == where && is_valid(b.local))
                value = local_ref(b.local, literal);
        if (!is_valid(value))
        {
            mark_failed();
            return;
        }
        arguments.push_back(value);
    }

    // CHK-427: the text uses what the `has` of the branches around it granted, which is how a compile learns what it
    // asks of the device, a shader model among it
    if (!granted.is_empty())
    {
        auto within = cc::vector<symbol_id>();
        for (auto const& fr : frames)
            within.push_back(fr.function);
        feature_uses.push_back(
            {.file = file(), .call = literal, .features = granted, .within = cc::move(within), .granted = granted});
    }

    consult_preambles_of(chosen);
    auto const return_label = current()->return_label;
    auto const result_type = current()->result;
    auto const is_void = !is_valid(result_type) || result_type == checked_module::void_type;
    auto const call = add_expr(is_void ? checked_module::void_type : result_type, literal,
                               flat_call{.callee = function,
                                         .is_pure = c.out.functions[c.out.at(function).info].is_pure,
                                         .arguments = add_list(arguments),
                                         .text = chosen});
    if (is_void)
        return add_stmt(from, flat_eval{.value = call});
    if (is_valid(return_label))
        add_stmt(from, flat_leave{.target = return_label, .value = call});
    else
        add_stmt(from, flat_return{.value = call});
}

void sgl::check::impl::flattener::judge_text_types()
{
    if (c.out.target_type_branches.empty())
        return;
    // what each text type this tree holds is on this compile: -1 for not yet seen, -2 for fields, else its spelling's
    // position in `entry.text_types`, or -3 where it has none
    auto decided = cc::vector<cc::pair<type_id, i32>>();
    auto const report_at = [&](flat_expr const& x, cc::string detail)
    {
        auto const chain = entry.at(x.inlined_through);
        unroll_reports.push_back({.kind = diagnostic_kind::invalid_target_text,
                                  .file = x.from.file,
                                  .where = c.span_of(x.from.file, x.from.expr),
                                  .detail = cc::move(detail),
                                  .site = chain.empty() ? call_site{} : chain[chain.size() - 1]});
        is_failed = true;
        meets_error = true;
    };
    auto const decide = [&](flat_expr const& x, type_id type) -> i32
    {
        for (auto const& d : decided)
            if (d.first == type)
                return d.second;
        auto const& name = c.out.name_of(type);
        auto const target = compiled_for();
        auto const chosen = chosen_type_branch(c.out, c.out.at(type).symbol, target);
        // EMIT-266: what every branch's condition consults is a variant of the type, taken or not (CHK-432)
        for (auto const& branch : c.out.target_type_branches)
            if (branch.type_symbol == c.out.at(type).symbol)
                for (auto const& node : branch.condition)
                    if (node.kind == target_condition::kind_t::has)
                        entry.consulted.set(feature(node.value));
        auto result = -3;
        if (chosen >= 0 && c.out.target_type_branches[chosen].is_fields)
            result = -2;
        else if (chosen < 0)
            report_at(x, cc::format("{} has no branch this compile takes, so it has no type here", name));
        else if (target.language == shading_language::sgl)
        {
            // a description writes no text, and a test runs on no target's type
            if (is_test)
                report_at(x, cc::format("a test reaches {}, which this compile spells in a target's own text, and no "
                                        "interpreter runs that",
                                        name));
        }
        else
        {
            auto const& branch = c.out.target_type_branches[chosen];
            for (auto i = isize(0); i < branch.languages.size() && result < 0; ++i)
                if (branch.languages[i] == target.language)
                {
                    result = i32(entry.text_types.size());
                    entry.text_types.push_back({.type = type, .spelling = branch.spellings[i]});
                }
            if (result < 0)
                report_at(x, cc::format("{} has no spelling in {}, the language this compile writes", name,
                                        k_shading_language_names[isize(target.language)]));
        }
        decided.push_back({type, result});
        return result;
    };
    auto const is_text_type = [&](type_id type)
    {
        return is_valid(type) && type != checked_module::error_type && c.out.at(type).kind == type_kind::structure
            && c.out.at(type).is_text_type;
    };
    for (auto i = isize(0); i < entry.exprs.size(); ++i)
    {
        auto const& x = entry.exprs[i];
        if (is_text_type(x.type) && decide(x, x.type) != -2 && x.node.is<flat_construct>())
            report_at(x, cc::format("{} is a target's own type on this compile, which no SGL constructor builds",
                                    c.out.name_of(x.type)));
        if (auto const* const m = x.node.try_as<flat_member>(); m != nullptr && is_valid(m->object))
        {
            auto const object = entry.exprs[index_of(m->object)].type;
            if (is_text_type(object) && decide(x, object) != -2)
                report_at(x, cc::format("{} is a target's own type on this compile, and its fields are its SGL "
                                        "branch's alone",
                                        c.out.name_of(object)));
        }
    }
}

void sgl::check::impl::flattener::place_target_layouts()
{
    if (c.target_layouts.empty() && c.unplaced_layouts.empty())
        return;
    auto const placed = [&](type_id type) -> type_id
    {
        for (auto const& [from, to] : c.target_layouts)
            if (from == type)
                return to;
        return type;
    };
    // CHK-526: where each field the check judged stands in the branch's record, by the branch that made it
    auto const places_of = [&](type_id to) -> cc::span<layout_place const>
    {
        for (auto const& b : c.out.target_type_branches)
            if (b.layout == to)
                return b.places;
        return {};
    };
    auto const report_at = [&](flat_expr const& x, diagnostic_kind kind, cc::string detail)
    {
        auto const chain = entry.at(x.inlined_through);
        unroll_reports.push_back({.kind = kind,
                                  .file = x.from.file,
                                  .where = c.span_of(x.from.file, x.from.expr),
                                  .detail = cc::move(detail),
                                  .site = chain.empty() ? call_site{} : chain[chain.size() - 1]});
        is_failed = true;
        meets_error = true;
    };
    // a node beside the construction it stands in, attributed to it
    auto const add_beside = [&](isize at, type_id type, decltype(flat_expr::node) node) -> flat_expr_id
    {
        auto const origin = entry.exprs[at].from;
        auto const through = entry.exprs[at].inlined_through;
        entry.exprs.push_back({.type = type, .from = origin, .inlined_through = through, .node = cc::move(node)});
        return flat_expr_id(entry.exprs.size() - 1);
    };
    auto const call_of = [&](isize at, cc::string_view op, flat_expr_id lhs, flat_expr_id rhs) -> flat_expr_id
    {
        auto const type = entry.at(lhs).type;
        type_id const types[] = {type, type};
        auto const callee = c.find_operator(entry.exprs[at].from.file, op, types);
        if (!is_valid(callee))
            return flat_expr_id::none;
        flat_expr_id const arguments[] = {lhs, rhs};
        return add_beside(at, type,
                          flat_call{.callee = callee,
                                    .intrinsic = c.out.at(callee).intrinsic,
                                    .is_pure = true,
                                    .arguments = add_list(arguments)});
    };
    auto const literal_of = [&](isize at, type_id type, u32 value)
    { return add_beside(at, type, flat_int_literal{.value = i32(value), .is_unsigned = true, .is_hex = true}); };

    auto is_reported = false;
    for (auto i = isize(0); i < entry.exprs.size(); ++i)
    {
        if (!is_reported && c.unplaced_layouts.values().contains(entry.exprs[i].type))
        {
            report_at(entry.exprs[i], diagnostic_kind::invalid_target_text,
                      cc::format("{} has no branch this compile takes, so it has no layout here",
                                 c.out.name_of(entry.exprs[i].type)));
            is_reported = true;
        }
        if (auto* const m = entry.exprs[i].node.try_as<flat_member>();
            m != nullptr && is_valid(m->object) && !m->is_swizzle())
        {
            auto const object = entry.exprs[index_of(m->object)].type;
            if (auto const to = placed(object); to != object)
            {
                auto const& place = places_of(to)[m->member];
                if (place.member < 0 || place.bits != 0)
                    report_at(entry.exprs[i], diagnostic_kind::unsupported_yet,
                              cc::format("a read or a write of {}.{} alone, which this compile {}",
                                         c.out.name_of(object), c.out.at(c.out.at(object).members)[m->member].name,
                                         place.member < 0 ? "has no field of" : "packs into the bits of a word"));
                else
                    m->member = place.member;
            }
        }
        auto* const k = entry.exprs[i].node.try_as<flat_construct>();
        if (k == nullptr)
            continue;
        auto const from = entry.exprs[i].type;
        auto const to = placed(from);
        if (to == from)
            continue;
        auto const arguments = cc::vector<flat_expr_id>::create_copy_of(entry.at(k->arguments));
        auto const places = cc::vector<layout_place>::create_copy_of(places_of(to));
        // its arguments are written in the branch's order, and an absent field's is dropped, which no effect may tell
        auto with_effect = 0;
        auto is_dropped_effect = false;
        for (auto a = isize(0); a < arguments.size(); ++a)
        {
            auto const has_effect = calls_impure(arguments[a], 0);
            with_effect += has_effect ? 1 : 0;
            is_dropped_effect = is_dropped_effect || (has_effect && places[a].member < 0);
        }
        if (with_effect >= 2 || is_dropped_effect)
        {
            report_at(entry.exprs[i], diagnostic_kind::unsupported_yet,
                      cc::format("a construction of {} whose arguments' effects this compile would {}",
                                 c.out.name_of(from), is_dropped_effect ? "drop" : "write in another order"));
            continue;
        }
        // CHK-526: each member of the record from the arguments it holds, a packed word ORing its fields in place
        auto members = cc::vector<flat_expr_id>::create_filled(c.out.at(to).members.count, flat_expr_id::none);
        for (auto a = isize(0); a < arguments.size(); ++a)
        {
            auto const& place = places[a];
            if (place.member < 0)
                continue;
            auto value = arguments[a];
            if (place.bits != 0)
            {
                auto const type = entry.at(value).type;
                auto const mask = place.bits == 32 ? 0xffff'ffffu : (1u << u32(place.bits)) - 1u;
                value = call_of(i, "&", value, literal_of(i, type, mask));
                if (place.offset != 0)
                    value = call_of(i, "<<", value, literal_of(i, type, u32(place.offset)));
                if (is_valid(members[place.member]))
                    value = call_of(i, "|", members[place.member], value);
            }
            members[place.member] = value;
        }
        // a word whose fields are all absent, and none is, is zero
        for (auto at = isize(0); at < members.size(); ++at)
            if (!is_valid(members[at]))
                members[at] = literal_of(i, c.out.at(c.out.at(to).members)[at].type, 0u);
        auto const list = add_list(members);
        entry.exprs[i].node.as<flat_construct>().arguments = list;
    }
    // the types last, since a field is renumbered from the type its object had
    for (auto& x : entry.exprs)
        x.type = placed(x.type);
    for (auto& l : entry.locals)
        l.type = placed(l.type);
}

void sgl::check::impl::flattener::consult_preambles_of(i32 text)
{
    if (text < 0 || text >= c.out.target_texts.size())
        return;
    auto const& body = c.out.target_texts[text];
    for (auto const& preamble : c.out.target_preambles)
        if (preamble.file == body.file && preamble.language == body.language)
            for (auto const& node : preamble.condition)
                if (node.kind == target_condition::kind_t::has)
                    entry.consulted.set(feature(node.value));
}

bool sgl::check::impl::flattener::could_take(flat_expr_id condition, isize first, bool wanted)
{
    auto literals = cc::vector<flat_expr_id>();
    for (auto const l : has_literals)
        if (isize(index_of(l)) >= first)
            literals.push_back(l);
    // decided by the target, an option or a constant alone, which no grant changes
    if (literals.empty())
        return false;
    // past a handful, every grant is too many to try, and the side is probed
    if (literals.size() > 10)
        return true;
    // a `has` a constant decision inside the condition folded away, a value `if` or a callee's `const if`, is no longer
    // in it, so flipping it flips nothing here; what the side consults may still be a variant, so it is probed
    struct reacher
    {
        flat_entry_point const& e;
        cc::vector<bool> reached;

        void expr(flat_expr_id id)
        {
            if (!is_valid(id) || isize(index_of(id)) >= reached.size() || reached[index_of(id)])
                return;
            reached[index_of(id)] = true;
            auto const& x = e.at(id);
            if (auto const* const b = x.node.try_as<flat_block>())
                body(b->body);
            for_each_operand(e, x, [&](flat_expr_id operand) { expr(operand); });
        }
        void body(ast::range_of<flat_stmt_id> range)
        {
            for (auto const st : e.at(range))
            {
                for_each_expr_of(e, e.at(st), [&](flat_expr_id inner) { expr(inner); });
                for_each_body_of(e, e.at(st), [&](ast::range_of<flat_stmt_id> nested) { body(nested); });
            }
        }
    };
    auto r = reacher{.e = entry, .reached = cc::vector<bool>::create_filled(entry.exprs.size(), false)};
    r.expr(condition);
    for (auto const l : literals)
        if (!r.reached[index_of(l)])
            return true;
    auto saved = cc::vector<bool>();
    for (auto const l : literals)
        saved.push_back(entry.exprs[index_of(l)].node.as<flat_bool_literal>().value);
    auto can = false;
    for (auto grant = u32(0); !can && grant < (1u << u32(literals.size())); ++grant)
    {
        for (auto i = isize(0); i < literals.size(); ++i)
            entry.exprs[index_of(literals[i])].node.as<flat_bool_literal>().value = ((grant >> u32(i)) & 1u) != 0;
        auto const value = constant_condition(condition);
        can = value.has_value() && value.value() == wanted;
    }
    for (auto i = isize(0); i < literals.size(); ++i)
        entry.exprs[index_of(literals[i])].node.as<flat_bool_literal>().value = saved[i];
    return can;
}
