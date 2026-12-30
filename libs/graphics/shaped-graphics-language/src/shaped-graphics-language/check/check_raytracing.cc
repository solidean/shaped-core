#include <clean-core/algorithm/sort.hh>
#include <clean-core/sequence/sequence.hh>
#include <clean-core/string/format.hh>
#include <shaped-graphics-language/check/impl/checker.hh>

using namespace sgl;
using namespace sgl::check;
using namespace sgl::check::impl;

// The ray-tracing stages and what their entry points take (the spec's raytracing file).

void checker::judge_ray_stage(symbol_id id, cc::function_ref<void(cc::string_view)> invalid)
{
    auto const& s = out.at(id);
    auto const& info = out.functions[s.info];
    auto const stage = info.entry_stage;
    auto const parameters = out.at(info.parameters);
    // an instance is named by its template, which is what a stage is handed
    auto const named = [&](type_id t)
    {
        if (t == checked_module::error_type)
            return cc::string_view();
        return is_valid(out.at(t).generic) ? cc::string_view(out.at(out.at(t).symbol).name) : out.name_of(t);
    };
    // CHK-342: wherever a stage names the attributes, as a report, a procedural hit or a procedural candidate, every
    // target passes them as a struct and holds 32 bytes of them at most
    auto const judge_attributes = [&](type_id attributes, cc::string_view what)
    {
        if (attributes == checked_module::error_type)
            return;
        auto const& a = out.at(attributes);
        if (a.kind != type_kind::structure || !is_valid(a.symbol) || is_prelude_file(out.at(a.symbol).file))
            invalid(cc::format("the attributes {} are a struct of the program, and {} is none", what,
                               out.name_of(attributes)));
        else if (auto const bytes = out.ray_data_bytes(attributes); bytes > checked_module::max_attribute_bytes)
            invalid(cc::format("the attributes {} take {} bytes, and a target holds at most {}", what, bytes,
                               checked_module::max_attribute_bytes));
    };

    // CHK-327: the stage inputs, each once, each of its type
    auto payloads = 0;
    auto rays = 0;
    auto hits = 0;
    auto candidates = 0;
    auto boxes = 0;
    for (auto const& p : parameters)
    {
        if (p.input != stage_input::none)
        {
            auto const& input = info_of(p.input);
            if (input.in_stage != stage && (input.also_in & stage_bit(stage)) == 0)
                invalid(cc::format("@{} is an input of the ray-tracing stages", input.name));
            else if (out.name_of(p.type) != input.type)
                invalid(cc::format("a @{} parameter is an {}", input.name, input.type));
            continue;
        }
        // CHK-328: the payload is a `mut` parameter of a struct, the caller's place
        if (p.is_mut)
        {
            ++payloads;
            if (p.type != checked_module::error_type
                && (out.at(p.type).kind != type_kind::structure || out.builtin_type_of(p.type) != nullptr))
                invalid(cc::format("{} is the payload, which is a struct", p.name));
            continue;
        }
        auto const type = named(p.type);
        if (type == "ray")
            ++rays;
        else if (type == "triangle_hit" || type == "procedural_hit")
            ++hits;
        else if (type == "triangle_candidate" || type == "procedural_candidate")
            ++candidates;
        else if (type == "procedural_box")
            ++boxes;
        else
            invalid(cc::format("{} is a {}, which no ray-tracing stage is handed", p.name, type));
        if (type == "procedural_hit" || type == "procedural_candidate")
            judge_attributes(out.at(p.type).element, cc::format("{} carries", p.name));
    }

    auto const result = named(info.result);
    switch (stage)
    {
    case stage::raygen:
        if (payloads + rays + hits + candidates + boxes > 0)
            invalid("a @raygen fun takes stage inputs alone: it starts rays, and no ray has reached it");
        if (info.result != checked_module::void_type)
            invalid("a @raygen fun returns nothing");
        break;
    case stage::miss:
        if (payloads != 1 || hits + candidates + boxes > 0 || rays > 1)
            invalid("a @miss fun takes its ray type's payload as `p: mut T`, and the ray it missed with, `r: ray`, if "
                    "it reads it");
        if (info.result != checked_module::void_type)
            invalid("a @miss fun returns nothing: what it gives back it writes to the payload");
        break;
    case stage::closest_hit:
        if (payloads != 1 || hits != 1 || candidates + rays + boxes > 0)
            invalid("a @closest_hit fun takes the hit, `h: triangle_hit` or `h: procedural_hit[A]`, and its ray type's "
                    "payload, `p: mut T`");
        if (info.result != checked_module::void_type)
            invalid("a @closest_hit fun returns nothing: what it gives back it writes to the payload");
        break;
    case stage::any_hit:
        if (payloads != 1 || candidates != 1 || hits + rays + boxes > 0)
            invalid("an @any_hit fun takes the candidate, `c: triangle_candidate` or `c: procedural_candidate[A]`, and "
                    "its ray type's payload, `p: mut T`");
        if (result != "hit_decision")
            invalid("an @any_hit fun returns its hit_decision");
        break;
    case stage::intersection:
        // CHK-342: an intersection is handed its box alone, no payload, and what it reports is the attributes a hit
        // hands on, which every target takes as a struct
        if (boxes != 1 || payloads + hits + candidates + rays > 0)
            invalid("an @intersection fun takes the box it decides, `b: procedural_box`, and nothing else: no payload "
                    "reaches it");
        if (result != "report")
            invalid("an @intersection fun returns what it reports, `report[A]`");
        else
            judge_attributes(out.at(info.result).element, "an @intersection fun reports");
        break;
    case stage::callable:
        // CHK-343: a callable is handed its parameter as the caller's place, and nothing a ray brings
        if (payloads != 1 || hits + candidates + rays + boxes > 0)
            invalid("a @callable fun takes the caller's parameter as `p: mut T`, and nothing else");
        if (info.result != checked_module::void_type)
            invalid("a @callable fun returns nothing: what it gives back it writes to its parameter");
        break;
    default:
        break;
    }
}

bool checker::is_ray_set(symbol_id symbol) const
{
    auto const& s = out.at(symbol);
    if (s.kind != symbol_kind::structure || !ast::is_valid(s.declaration))
        return false;
    auto const* const d = ast_of(s.file).at(s.declaration).node.try_as<ast::struct_decl>();
    return d != nullptr && d->is_ray_set;
}

cc::optional<ray_trace> checker::ray_type_of(i32 file, ast::expr_id expr)
{
    auto const* const member = ast_of(file).at(expr).node.try_as<ast::member>();
    if (member == nullptr || !ast::is_valid(member->object))
        return cc::nullopt;
    // `set.ray`, or `m.set.ray` for a set of a module the file uses
    auto const& object = ast_of(file).at(member->object).node;
    auto const* const n = object.try_as<ast::name>();
    auto const* const qualified = object.try_as<ast::member>();
    auto const* const module_name = qualified != nullptr && ast::is_valid(qualified->object)
                                      ? ast_of(file).at(qualified->object).node.try_as<ast::name>()
                                      : nullptr;
    if (n == nullptr && module_name == nullptr)
        return cc::nullopt;
    if (module_name != nullptr && used_module(file, text_of(file, module_name->where)) < 0)
        return cc::nullopt;
    auto const* const found = ray_set_candidates(file, text_of(file, span_of(file, member->object)));
    if (found == nullptr || found->empty() || !is_ray_set(found->front()))
        return cc::nullopt;
    auto const set = found->front();
    if (demand(set, file, span_of(file, expr)) != symbol_state::checked)
        return cc::nullopt;
    auto const members = out.at(out.at(out.at(set).type).members);
    for (auto i = isize(0); i < members.size(); ++i)
        if (members[i].name == text_of(file, member->name))
        {
            set_target(file, member->object, {.kind = target_kind::symbol, .symbol = set});
            return ray_trace{.file = file, .call = ast::expr_id::none, .set = set, .ray = i32(i)};
        }
    report(diagnostic_kind::unknown_member, file, member->name,
           cc::format("{} has no ray type {}", out.at(set).name, text_of(file, member->name)));
    // a trace still, so nothing else reads the set as a value
    return ray_trace{.file = file, .set = set, .ray = -1};
}

type_id checker::check_pipeline_trace(function_scope& scope, ast::expr_id id, ast::call const& call, ray_trace ray)
{
    auto const file = scope.file;
    auto const& ast = ast_of(file);
    auto const arguments = ast.at(call.arguments);
    auto const where = span_of(file, id);
    auto is_sound = true;

    // world, the ray, the ray type, the payload, then `flags`, `mask`, `reorder` and `reorder_bits` by name
    auto reorder = ast::expr_id::none;
    auto reorder_bits = ast::expr_id::none;
    for (auto i = isize(4); i < arguments.size(); ++i)
    {
        auto const name = text_of(file, arguments[i].name);
        if (name == "flags")
            is_sound = check_expected(scope, arguments[i].value, type_of_builtin("ray_flags", file, where))
                        != checked_module::error_type
                    && is_sound;
        else if (name == "mask")
            is_sound = check_expected(scope, arguments[i].value, type_of_builtin(builtins::k_int, file, where))
                        != checked_module::error_type
                    && is_sound;
        else if (name == "reorder")
            reorder = arguments[i].value;
        else if (name == "reorder_bits")
            reorder_bits = arguments[i].value;
        else
        {
            report(diagnostic_kind::no_matching_overload, file, span_of(file, arguments[i].form),
                   "a trace takes the structure, the ray, the ray type and the payload, then `flags`, `mask`, "
                   "`reorder` and `reorder_bits` by name");
            is_sound = false;
        }
    }
    // CHK-434: a hit object is regrouped by `h.reorder(…)`, between its trace and its invocation
    if (ray.kind == ray_trace_kind::hit_object && (ast::is_valid(reorder) || ast::is_valid(reorder_bits)))
    {
        report(diagnostic_kind::no_matching_overload, file,
               span_of(file, ast::is_valid(reorder) ? reorder : reorder_bits),
               "a trace_hit is regrouped by its hit object's `h.reorder()` or `h.reorder(hint, bits)`");
        reorder = ast::expr_id::none;
        reorder_bits = ast::expr_id::none;
        is_sound = false;
    }
    // CHK-433: `reorder` is a constant bool, the hit alone, or a uint hint whose low `reorder_bits` bits join it
    if (ast::is_valid(reorder))
    {
        auto const bool_type = type_of_builtin(builtins::k_bool, file, where);
        auto const uint_type = type_of_builtin(builtins::k_uint, file, where);
        auto const type = number_of(file, reorder).is_number ? check_expected(scope, reorder, uint_type)
                                                             : check_expr(scope, reorder);
        if (type == bool_type)
        {
            if (!known_condition(file, reorder).has_value())
            {
                report(diagnostic_kind::invalid_constant_argument, file, span_of(file, reorder),
                       "`reorder` is a constant bool, or a uint hint: `reorder = true`, `reorder = material`");
                is_sound = false;
            }
            if (ast::is_valid(reorder_bits))
            {
                report(diagnostic_kind::no_matching_overload, file, span_of(file, reorder_bits),
                       "`reorder_bits` counts the bits of a uint hint, and `reorder = true` regroups by the hit alone");
                is_sound = false;
            }
        }
        else if (type == uint_type)
        {
            // checked as any expression is, so a const or an arithmetic of literals is flattened like one
            auto const is_int = ast::is_valid(reorder_bits)
                             && check_expected(scope, reorder_bits, type_of_builtin(builtins::k_int, file, where))
                                    != checked_module::error_type;
            auto const bits = is_int ? constant_count(file, reorder_bits, &scope) : cc::nullopt;
            if (!bits.has_value() || bits.value() < 1 || bits.value() > 16)
            {
                report(diagnostic_kind::invalid_constant_argument, file,
                       span_of(file, ast::is_valid(reorder_bits) ? reorder_bits : reorder),
                       "a uint hint says how many of its low bits regroup by, as an int constant from 1 to 16: "
                       "`reorder_bits = 4`");
                is_sound = false;
            }
        }
        else if (type != checked_module::error_type)
        {
            report(diagnostic_kind::type_mismatch, file, span_of(file, reorder),
                   cc::format("`reorder` is a constant bool or a uint hint, and this is {}", out.name_of(type)));
            is_sound = false;
        }
        else
            is_sound = false;
    }
    else if (ast::is_valid(reorder_bits))
    {
        report(diagnostic_kind::no_matching_overload, file, span_of(file, reorder_bits),
               "`reorder_bits` counts the bits of a `reorder` hint, which this trace has none of");
        is_sound = false;
    }

    handed.push_back(arguments[0].value);
    auto const world = check_expr(scope, arguments[0].value);
    handed.remove_back();
    if (world != checked_module::error_type && out.at(world).kind != type_kind::acceleration_structure)
    {
        report(diagnostic_kind::type_mismatch, file, span_of(file, arguments[0].value),
               cc::format("a trace runs against an acceleration_structure, and this is {}", out.name_of(world)));
        is_sound = false;
    }
    auto const ray_type = prelude_type("ray");
    is_sound = check_expected(scope, arguments[1].value, ray_type) != checked_module::error_type && is_sound;

    // CHK-329: the payload is the ray type's, handed over as the caller's place
    auto const payload = out.at(out.at(out.at(ray.set).type).members)[ray.ray].type;
    if (!arguments[3].is_mut)
    {
        report(diagnostic_kind::no_matching_overload, file, span_of(file, arguments[3].form),
               "the payload is the caller's place, handed over as `mut p`");
        is_sound = false;
    }
    auto const given = check_expr(scope, arguments[3].value);
    if (given != checked_module::error_type && given != payload)
    {
        report(diagnostic_kind::type_mismatch, file, span_of(file, arguments[3].value),
               cc::format("{}.{} carries {}, and this payload is {}", out.at(ray.set).name,
                          out.at(out.at(out.at(ray.set).type).members)[ray.ray].name, out.name_of(payload),
                          out.name_of(given)));
        is_sound = false;
    }
    else if (given != checked_module::error_type && arguments[3].is_mut
             && !judge_place(scope, arguments[3].value, "a payload"))
        is_sound = false;

    if (!is_sound)
        return checked_module::error_type;
    ray.call = id;
    ray.caller = scope.function;
    out.ray_traces.push_back(ray);
    return ray.kind == ray_trace_kind::hit_object ? type_of_builtin("hit_object", file, where)
                                                  : checked_module::void_type;
}

type_id checker::check_hit_invoke(function_scope& scope, ast::expr_id id, ast::call const& call)
{
    auto const file = scope.file;
    auto const& ast = ast_of(file);
    auto const& member = ast.at(call.callee).node.as<ast::member>();
    auto const arguments = ast.at(call.arguments);

    // CHK-434: the hit object of a let a trace_hit gave, so the payload is known to be its ray type's
    auto const* const hit = [&]() -> hit_let const*
    {
        auto const* const n = ast.at(member.object).node.try_as<ast::name>();
        auto const* const local = n == nullptr ? nullptr : scope.find_local(text_of(file, n->where));
        if (local == nullptr || local->where.kind != target_kind::local)
            return nullptr;
        for (auto const& h : hit_lets)
            if (h.file == file && h.statement == local->where.index)
                return &h;
        return nullptr;
    }();
    if (hit == nullptr)
    {
        (void)check_arguments(scope, call.arguments, false);
        unsupported(file, span_of(file, member.object), "an invocation of a hit object no `let h = trace_hit(…)` holds");
        return checked_module::error_type;
    }
    if (arguments.size() != 1 || !arguments[0].name.empty())
    {
        (void)check_arguments(scope, call.arguments, false);
        report(diagnostic_kind::no_matching_overload, file, span_of(file, id),
               "a hit object is invoked with the payload alone, as the caller's place: `h.invoke(mut p)`");
        return checked_module::error_type;
    }

    auto const payload = out.at(out.at(out.at(hit->set).type).members)[hit->ray].type;
    auto const given = check_expr(scope, arguments[0].value);
    if (!arguments[0].is_mut)
    {
        report(diagnostic_kind::no_matching_overload, file, span_of(file, arguments[0].form),
               "the payload is the caller's place, handed over as `mut p`");
        return checked_module::error_type;
    }
    if (given != checked_module::error_type && given != payload)
    {
        report(diagnostic_kind::type_mismatch, file, span_of(file, arguments[0].value),
               cc::format("the hit object traced {}.{}, which carries {}, and this payload is {}",
                          out.at(hit->set).name, out.at(out.at(out.at(hit->set).type).members)[hit->ray].name,
                          out.name_of(payload), out.name_of(given)));
        return checked_module::error_type;
    }
    if (given == checked_module::error_type || !judge_place(scope, arguments[0].value, "a payload"))
        return checked_module::error_type;
    out.ray_traces.push_back({.file = file,
                              .call = id,
                              .set = hit->set,
                              .ray = hit->ray,
                              .caller = scope.function,
                              .kind = ray_trace_kind::invoke});
    return checked_module::void_type;
}

auto checker::find_hit_object_misuse(flat_entry_point const& e) const -> cc::optional<hit_object_misuse>
{
    // only a trace gives one, and no stage is handed one
    if (e.traced_rays.empty())
        return {};
    auto const is_hit_object = [&](type_id type)
    {
        auto const* const record = out.builtin_type_of(type);
        return record != nullptr && record->name == "hit_object";
    };
    auto const holds = [&](auto const& self, type_id type) -> bool
    {
        if (!is_valid(type) || type == checked_module::error_type)
            return false;
        if (out.builtin_type_of(type) != nullptr)
            return is_hit_object(type);
        auto const& t = out.at(type);
        if (t.kind == type_kind::array)
            return self(self, t.element);
        if (t.kind != type_kind::structure)
            return false;
        for (auto const& m : out.at(t.members))
            if (m.type != type && self(self, m.type))
                return true;
        return false;
    };
    auto const handed_on = [](origin where)
    {
        return hit_object_misuse{.where = where,
                                 .detail = "a hit object an `if` or a `return` hands on, which is no `let h = "
                                           "trace_hit(…)`"};
    };
    for (auto const& x : e.exprs)
    {
        if (!holds(holds, x.type))
            continue;
        if (!is_hit_object(x.type))
            return hit_object_misuse{
                .where = x.from,
                .detail
                = cc::format("a {} holding a hit object, which is no `let h = trace_hit(…)`", out.name_of(x.type))};
        auto const* const call = x.node.try_as<flat_call>();
        auto const* const record
            = call != nullptr && is_valid(call->intrinsic) ? out.builtin_function(call->intrinsic) : nullptr;
        if (!x.node.is<flat_local_ref>() && (record == nullptr || record->name != "trace_hit_ray"))
            return handed_on(x.from);
    }
    for (auto const& s : e.stmts)
    {
        if (auto const* const var = s.node.try_as<flat_var>(); var != nullptr && holds(holds, e.at(var->local).type))
            return handed_on(s.from);
        if (auto const* const assign = s.node.try_as<flat_assign>();
            assign != nullptr && holds(holds, e.at(assign->place).type))
            return handed_on(s.from);
        if (auto const* const print = s.node.try_as<flat_print>())
            for (auto const value : e.at(print->values))
                if (holds(holds, e.at(value).type))
                    return hit_object_misuse{.where = e.at(value).from, .detail = "a print of a hit object"};
    }
    return {};
}

type_id checker::payload_of(symbol_id entry) const
{
    for (auto const& p : out.at(out.functions[out.at(entry).info].parameters))
        if (p.is_mut)
            return p.type;
    return type_id::none;
}

cc::vector<symbol_id> const* checker::ray_set_candidates(i32 file, cc::string_view text) const
{
    // CHK-329: `m.set` names a set module `m` declares, as any of its names is reached
    if (auto const dot = text.find('.'); dot > 0)
    {
        auto const module = used_module(file, text.subview({.offset = 0, .size = dot}));
        return module < 0 ? nullptr : module_scopes[module].get_ptr(text.subview(dot + 1));
    }
    return seen_from(file, text);
}

symbol_id checker::ray_set_named(i32 file, source_span name)
{
    auto const text = text_of(file, name);
    auto const* const found = ray_set_candidates(file, text);
    if (found == nullptr || found->empty())
    {
        report(diagnostic_kind::unknown_name, file, name, text);
        return symbol_id::none;
    }
    if (!is_ray_set(found->front()))
    {
        report(diagnostic_kind::invalid_pipeline, file, name, cc::format("{} is no ray set: `rays {}:`", text, text));
        return symbol_id::none;
    }
    return demand(found->front(), file, name) == symbol_state::checked ? found->front() : symbol_id::none;
}

symbol_id checker::ray_entry_named(i32 file, ast::expr_id value, stage wanted)
{
    auto const* const n = ast::is_valid(value) ? ast_of(file).at(value).node.try_as<ast::name>() : nullptr;
    if (n == nullptr)
    {
        report(diagnostic_kind::invalid_pipeline, file, span_of(file, value),
               cc::format("a @{} stage is filled by the name of an entry point", stage_name(wanted)));
        return symbol_id::none;
    }
    auto const text = text_of(file, n->where);
    auto const* const found = seen_from(file, text);
    if (found == nullptr || found->empty())
    {
        report(diagnostic_kind::unknown_name, file, n->where, text);
        return symbol_id::none;
    }
    for (auto const candidate : *found)
    {
        if (out.at(candidate).kind != symbol_kind::function)
            continue;
        if (demand(candidate, file, n->where) != symbol_state::checked)
            return symbol_id::none;
        auto const& info = out.functions[out.at(candidate).info];
        if (info.entry_stage == stage::none)
            continue;
        if (!notes[out.at(candidate).info].is_valid_entry)
            return symbol_id::none;
        if (info.entry_stage != wanted)
        {
            report(diagnostic_kind::invalid_pipeline, file, n->where,
                   cc::format("{} is no @{} entry point", text, stage_name(wanted)));
            return symbol_id::none;
        }
        set_target(file, value, {.kind = target_kind::overload, .symbol = candidate});
        return candidate;
    }
    report(diagnostic_kind::invalid_pipeline, file, n->where, cc::format("{} is no entry point", text));
    return symbol_id::none;
}

void checker::compile_hit_group(symbol_id id)
{
    auto const file = out.at(id).file;
    auto const& ast = ast_of(file);
    auto const& p = ast.at(out.at(id).declaration).node.as<ast::pipeline_decl>();
    auto const fail_symbol = [&] { out.symbols.own(index_of(id)).state = symbol_state::failed; };
    auto is_failed = false;
    auto const fail = [&](source_span where, cc::string detail)
    {
        report(diagnostic_kind::invalid_pipeline, file, where, cc::move(detail));
        is_failed = true;
    };

    auto const set = ray_set_named(file, p.ray_set);
    if (!is_valid(set))
        return fail_symbol();
    auto const rays = out.at(out.at(out.at(set).type).members);
    auto records = cc::vector<symbol_id>::create_filled(rays.size() * 2, symbol_id::none);
    auto intersection = symbol_id::none;
    auto is_procedural = false;
    // CHK-330: one line per setting, and so at most one record per ray type
    auto seen = cc::vector<cc::string_view>();

    for (auto const& s : ast.at(p.settings))
    {
        auto const* const n = ast::is_valid(s.path) ? ast.at(s.path).node.try_as<ast::name>() : nullptr;
        auto const where = span_of(file, s.form);
        if (n == nullptr)
        {
            fail(where, "a hit group sets `geometry`, `intersection`, and one line per ray type of its set");
            continue;
        }
        auto const name = text_of(file, n->where);
        auto const& value = ast.at(s.value).node;
        if (seen.values().any([&](cc::string_view line) { return line == name; }))
        {
            fail(where, cc::format("{} is set twice", name));
            continue;
        }
        seen.push_back(name);
        if (name == "geometry")
        {
            auto const* const dot = value.try_as<ast::leading_dot>();
            auto const kind = dot == nullptr ? cc::string_view() : text_of(file, dot->name);
            if (kind != "triangles" && kind != "procedural")
                fail(where, "a hit group's geometry is `.triangles` or `.procedural`");
            is_procedural = kind == "procedural";
            continue;
        }
        if (name == "intersection")
        {
            intersection = ray_entry_named(file, s.value, stage::intersection);
            is_failed = is_failed || !is_valid(intersection);
            continue;
        }
        auto ray = isize(-1);
        for (auto i = isize(0); i < rays.size(); ++i)
            if (rays[i].name == name)
                ray = i;
        if (ray < 0)
        {
            fail(n->where, cc::format("{} is no ray type of {}", name, out.at(set).name));
            continue;
        }
        // `()` leaves the ray type's record empty: every candidate is accepted, and no closest hit runs
        auto elements = ast::range_of<ast::argument>();
        if (auto const* const o = value.try_as<ast::object>())
            elements = o->elements;
        else if (auto const* const t = value.try_as<ast::tuple>())
            elements = t->elements;
        else
        {
            fail(where, "a ray type's record is `(closest_hit = f, any_hit = g)`, either left out");
            continue;
        }
        for (auto const& element : ast.at(elements))
        {
            auto const slot = element.name.empty() ? cc::string_view() : text_of(file, element.name);
            auto const wanted = slot == "closest_hit" ? stage::closest_hit
                              : slot == "any_hit"     ? stage::any_hit
                                                      : stage::none;
            if (wanted == stage::none)
            {
                fail(span_of(file, element.form), "a record names its `closest_hit` and its `any_hit`");
                continue;
            }
            auto& into = records[ray * 2 + (wanted == stage::any_hit ? 1 : 0)];
            if (is_valid(into))
                fail(span_of(file, element.form), cc::format("{}.{} is set twice", name, slot));
            into = ray_entry_named(file, element.value, wanted);
            if (!is_valid(into))
            {
                is_failed = true;
                continue;
            }
            // CHK-330: a record's shaders carry the payload of its ray type
            if (auto const payload = payload_of(into); payload != rays[ray].type)
                fail(span_of(file, element.value),
                     cc::format("{} takes {}, and {}.{} carries {}", text_of(file, span_of(file, element.value)),
                                out.name_of(payload), out.at(set).name, name, out.name_of(rays[ray].type)));
        }
    }
    // CHK-330: a record's shaders are handed what the group's geometry hits, and a procedural group's attributes are
    // the ones its intersection reports
    auto const attributes
        = is_valid(intersection) ? out.at(out.functions[out.at(intersection).info].result).element : type_id::none;
    for (auto i = isize(0); i < records.size(); ++i)
    {
        if (!is_valid(records[i]))
            continue;
        for (auto const& q : out.at(out.functions[out.at(records[i]).info].parameters))
        {
            if (q.is_mut || q.input != stage_input::none)
                continue;
            auto const& t = out.at(q.type);
            auto const is_procedural_type = is_valid(t.generic);
            if (is_procedural_type != is_procedural)
                fail(span_of(file, out.at(id).declaration),
                     cc::format("{} takes {}, and this group's geometry is {}", out.at(records[i]).name,
                                out.name_of(q.type), is_procedural ? "procedural" : "triangles"));
            else if (is_procedural_type && is_valid(attributes) && t.element != attributes)
                fail(span_of(file, out.at(id).declaration),
                     cc::format("{} takes {}, and {} reports {}", out.at(records[i]).name, out.name_of(q.type),
                                out.at(intersection).name, out.name_of(attributes)));
        }
    }
    if (is_procedural && !is_valid(intersection))
        fail(span_of(file, out.at(id).declaration), "a procedural hit group has an intersection");
    if (!is_procedural && is_valid(intersection))
        fail(span_of(file, out.at(id).declaration), "a hit group with an intersection is procedural: `geometry = "
                                                    ".procedural`");
    if (is_failed)
        return fail_symbol();

    out.symbols.own(index_of(id)).info = i32(out.pipelines.size());
    out.pipelines.push_back({
        .symbol = id,
        .kind = pipeline_kind::hit_group,
        .ray_set = set,
        .records = {.first = u32(out.binding_lists.size()), .count = u32(records.size())},
        .intersection = intersection,
        .is_procedural = is_procedural,
    });
    out.binding_lists.push_back_range(records);
}

void checker::compile_raytracing_pipeline(symbol_id id)
{
    auto const file = out.at(id).file;
    auto const& ast = ast_of(file);
    auto const decl = out.at(id).declaration;
    auto const& p = ast.at(decl).node.as<ast::pipeline_decl>();
    auto const fail_symbol = [&] { out.symbols.own(index_of(id)).state = symbol_state::failed; };
    auto is_failed = false;
    auto const fail = [&](source_span where, cc::string detail)
    {
        report(diagnostic_kind::invalid_pipeline, file, where, cc::move(detail));
        is_failed = true;
    };
    if (p.is_short_form)
    {
        fail(span_of(file, decl), "a @raytracing pipeline names its shaders in a block of settings");
        return fail_symbol();
    }

    // CHK-331: a setting stated twice would leave which line holds to the reader
    auto seen = cc::vector<cc::string_view>();
    auto const is_first = [&](cc::string_view setting, source_span where)
    {
        if (seen.values().any([&](cc::string_view s) { return s == setting; }))
        {
            fail(where, cc::format("{} is set twice", setting));
            return false;
        }
        seen.push_back(setting);
        return true;
    };

    // the ray set first, which every other line is read against
    auto set = symbol_id::none;
    for (auto const& s : ast.at(p.settings))
        if (auto const* const n = ast::is_valid(s.path) ? ast.at(s.path).node.try_as<ast::name>() : nullptr;
            n != nullptr && text_of(file, n->where) == "rays")
        {
            auto const& value = ast.at(s.value).node;
            if (!is_first("rays", span_of(file, s.form)))
                continue;
            // a set of the file, or `m.set` of a module it uses
            if (!value.is<ast::name>() && !value.is<ast::member>())
                fail(span_of(file, s.form), "`rays` names a ray set");
            else
                set = ray_set_named(file, span_of(file, s.value));
        }
    if (!is_valid(set))
    {
        if (!is_failed)
            fail(span_of(file, decl), "a @raytracing pipeline names its ray set: `rays = <set>`");
        return fail_symbol();
    }
    auto const rays = out.at(out.at(out.at(set).type).members);

    auto raygen = symbol_id::none;
    auto misses = cc::vector<symbol_id>::create_filled(rays.size(), symbol_id::none);
    auto groups = cc::vector<symbol_id>();
    auto has_host = false;
    auto depth = cc::optional<i32>();
    for (auto const& s : ast.at(p.settings))
    {
        auto const where = span_of(file, s.form);
        auto const& path = ast.at(s.path).node;
        auto const& value = ast.at(s.value).node;
        if (auto const* const m = path.try_as<ast::member>())
        {
            auto const* const head = ast::is_valid(m->object) ? ast.at(m->object).node.try_as<ast::name>() : nullptr;
            if (head == nullptr || text_of(file, head->where) != "miss")
            {
                fail(where, "a @raytracing pipeline sets `rays`, `raygen`, `miss.<ray>`, `hit_groups` and "
                            "`max_recursion_depth`");
                continue;
            }
            auto const name = text_of(file, m->name);
            auto ray = isize(-1);
            for (auto i = isize(0); i < rays.size(); ++i)
                if (rays[i].name == name)
                    ray = i;
            if (ray < 0)
            {
                fail(m->name, cc::format("{} is no ray type of {}", name, out.at(set).name));
                continue;
            }
            if (is_valid(misses[ray]))
                fail(where, cc::format("miss.{} is set twice", name));
            misses[ray] = ray_entry_named(file, s.value, stage::miss);
            if (!is_valid(misses[ray]))
                is_failed = true;
            else if (auto const payload = payload_of(misses[ray]); payload != rays[ray].type)
                fail(span_of(file, s.value),
                     cc::format("{} takes {}, and {}.{} carries {}", out.at(misses[ray]).name, out.name_of(payload),
                                out.at(set).name, name, out.name_of(rays[ray].type)));
            continue;
        }
        auto const* const n = path.try_as<ast::name>();
        auto const name = n == nullptr ? cc::string_view() : text_of(file, n->where);
        if (name == "rays")
            continue;
        if (name == "raygen")
        {
            if (!is_first(name, where))
                continue;
            raygen = ray_entry_named(file, s.value, stage::raygen);
            is_failed = is_failed || !is_valid(raygen);
            continue;
        }
        if (name == "hit_groups")
        {
            if (!is_first(name, where))
                continue;
            // a group, `.host`, or a round list of them
            auto listed = cc::vector<ast::expr_id>();
            if (auto const* const t = value.try_as<ast::tuple>())
            {
                for (auto const& element : ast.at(t->elements))
                    if (!element.name.empty() || element.is_splat || element.is_mut)
                        fail(span_of(file, element.form), "hit_groups lists its groups by name alone");
                    else
                        listed.push_back(element.value);
            }
            else if (value.is<ast::name>() || value.is<ast::leading_dot>())
                listed.push_back(s.value);
            else
            {
                fail(where, "hit_groups is a hit group, `.host`, or a round list of them");
                continue;
            }
            auto const count = listed.size();
            for (auto i = isize(0); i < count; ++i)
            {
                auto const v = listed[i];
                auto const& e = ast.at(v).node;
                if (auto const* const dot = e.try_as<ast::leading_dot>();
                    dot != nullptr && text_of(file, dot->name) == "host")
                {
                    // `.host` is last: the host's hit groups follow the listed ones in the table
                    if (i != count - 1)
                        fail(span_of(file, v), "`.host` stands last among the hit groups");
                    has_host = true;
                    continue;
                }
                auto const* const g = e.try_as<ast::name>();
                auto const text = g == nullptr ? cc::string_view() : text_of(file, g->where);
                auto const* const found = g == nullptr ? nullptr : seen_from(file, text);
                auto group = symbol_id::none;
                if (found != nullptr)
                    for (auto const candidate : *found)
                        if (out.at(candidate).kind == symbol_kind::pipeline
                            && ast_of(out.at(candidate).file)
                                   .at(out.at(candidate).declaration)
                                   .node.as<ast::pipeline_decl>()
                                   .is_hit_group)
                            group = candidate;
                if (!is_valid(group))
                {
                    fail(span_of(file, v), cc::format("{} is no hit group", text_of(file, span_of(file, v))));
                    continue;
                }
                if (demand(group, file, g->where) != symbol_state::checked)
                {
                    is_failed = true;
                    continue;
                }
                set_target(file, v, {.kind = target_kind::symbol, .symbol = group});
                if (out.pipelines[out.at(group).info].ray_set != set)
                    fail(g->where, cc::format("{} is a hit group for {}, and this pipeline's rays are {}", text,
                                              out.at(out.pipelines[out.at(group).info].ray_set).name, out.at(set).name));
                groups.push_back(group);
            }
            continue;
        }
        if (name == "max_recursion_depth")
        {
            if (!is_first(name, where))
                continue;
            auto const parsed = parse_literal_integer(text_of(file, span_of(file, s.value)));
            if (!parsed.has_value() || parsed.value() < 1 || parsed.value() > 31)
                fail(span_of(file, s.value), "max_recursion_depth is an int literal from 1 to 31");
            else
                depth = i32(parsed.value());
            continue;
        }
        fail(where, "a @raytracing pipeline sets `rays`, `raygen`, `miss.<ray>`, `hit_groups` and "
                    "`max_recursion_depth`");
    }
    if (!is_valid(raygen) && !is_failed)
        fail(span_of(file, decl), "a @raytracing pipeline has a raygen: `raygen = <entry point>`");
    // CHK-331: the depth is derived where the trace graph is known whole, and a bound only the host's groups need
    if (depth.has_value() && !has_host)
        fail(span_of(file, decl), "max_recursion_depth is derived from what the shaders trace; it is declared only "
                                  "beside `.host` hit groups");
    if (!depth.has_value() && has_host && !is_failed)
        fail(span_of(file, decl), "a pipeline with `.host` hit groups declares `max_recursion_depth`, which those "
                                  "groups' traces may not exceed");
    if (is_failed)
        return fail_symbol();

    // CHK-331: one layout serves every shader of the pipeline, so their binding lists agree by position
    auto layout = cc::vector<symbol_id>();
    auto inline_constants = symbol_id::none;
    {
        auto entries = cc::vector<symbol_id>();
        entries.push_back(raygen);
        entries.push_back_range(misses);
        for (auto const group : groups)
        {
            entries.push_back_range(out.at(out.pipelines[out.at(group).info].records));
            entries.push_back(out.pipelines[out.at(group).info].intersection);
        }
        // CHK-343: every callables table of the reached modules joins every ray-tracing pipeline; the section's order
        // (CHK-562) is made after every symbol compiled, and only which tables join matters here
        for (auto i = isize(0); i < out.symbols.size(); ++i)
        {
            auto const table = symbol_id(i);
            auto const& t = out.at(table);
            if (t.kind != symbol_kind::pipeline || !ast::is_valid(t.declaration) || !out.is_reached_file(t.file)
                || !ast_of(t.file).at(t.declaration).node.as<ast::pipeline_decl>().is_callables)
                continue;
            if (demand(table, file, span_of(file, decl)) == symbol_state::checked)
                entries.push_back_range(out.at(out.pipelines[out.at(table).info].records));
        }
        auto lists = cc::vector<cc::vector<symbol_id>>();
        for (auto const entry : entries)
        {
            if (!is_valid(entry))
                continue;
            auto list = cc::vector<symbol_id>();
            for (auto const b : out.at(out.functions[out.at(entry).info].bindings))
            {
                if (out.bindings[out.at(b).info].is_inline)
                {
                    if (is_valid(inline_constants) && inline_constants != b)
                        fail(span_of(file, decl), cc::format("the shaders list two @inline bindings, {} and {}, and a "
                                                             "pipeline has one",
                                                             out.at(inline_constants).name, out.at(b).name));
                    inline_constants = b;
                    continue;
                }
                list.push_back(b);
            }
            lists.push_back(cc::move(list));
        }
        for (auto const& list : lists)
            if (list.size() > layout.size())
                layout = list;
        for (auto const& list : lists)
            for (auto i = isize(0); i < list.size(); ++i)
                if (list[i] != layout[i])
                {
                    fail(span_of(file, decl), cc::format("group {} is {} to one shader and {} to another: the binding "
                                                         "lists agree by position",
                                                         i, out.at(list[i]).name, out.at(layout[i]).name));
                    break;
                }
    }
    if (is_failed)
        return fail_symbol();

    out.symbols.own(index_of(id)).info = i32(out.pipelines.size());
    auto const first = u32(out.binding_lists.size());
    out.binding_lists.push_back_range(misses);
    out.binding_lists.push_back_range(groups);
    out.binding_lists.push_back_range(layout);
    out.pipelines.push_back({
        .symbol = id,
        .kind = pipeline_kind::raytracing,
        .layout = {.first = first + u32(misses.size() + groups.size()), .count = u32(layout.size())},
        .inline_constants = inline_constants,
        .ray_set = set,
        .raygen = raygen,
        .misses = {.first = first, .count = u32(misses.size())},
        .hit_groups = {.first = first + u32(misses.size()), .count = u32(groups.size())},
        .has_host_hit_groups = has_host,
        .max_recursion_depth = depth.value_or(0),
    });
}

void checker::judge_trace_graphs()
{
    auto const traced_by = [&](symbol_id entry) -> cc::span<flat_traced_ray const>
    {
        for (auto const& e : out.entry_points)
            if (e.function == entry)
                return e.traced_rays;
        return {};
    };
    // a lower layer's pipelines were judged when it was checked, and are shared
    for (auto i = out.pipelines.shared_size(); i < out.pipelines.size(); ++i)
    {
        auto& pipeline = out.pipelines.own(i);
        if (pipeline.kind != pipeline_kind::raytracing)
            continue;
        auto const file = out.at(pipeline.symbol).file;
        auto const where = span_of(file, out.at(pipeline.symbol).declaration);
        auto const count = out.at(out.at(out.at(pipeline.ray_set).type).members).size();
        // CHK-331: a trace's contribution, multiplier and miss are positions in the pipeline's own set, so a trace of
        // another set's ray type would run against this set's records with the wrong payload
        auto is_foreign = false;
        auto const judge_sets = [&](symbol_id entry)
        {
            if (!is_valid(entry))
                return;
            for (auto const& t : traced_by(entry))
                if (t.set != pipeline.ray_set)
                {
                    report(diagnostic_kind::invalid_pipeline, file, where,
                           cc::format("{} traces {}.{}, and this pipeline's rays are {}", out.at(entry).name,
                                      out.at(t.set).name, out.at(out.at(out.at(t.set).type).members)[t.ray].name,
                                      out.at(pipeline.ray_set).name));
                    is_foreign = true;
                }
        };
        judge_sets(pipeline.raygen);
        for (auto const miss : out.at(pipeline.misses))
            judge_sets(miss);
        for (auto const group : out.at(pipeline.hit_groups))
            for (auto r = isize(0); r < count; ++r)
                judge_sets(out.at(out.pipelines[out.at(group).info].records)[r * 2]);
        if (is_foreign)
        {
            out.symbols.own(index_of(pipeline.symbol)).state = symbol_state::failed;
            continue;
        }

        // the ray types a trace of each ray type reaches: its miss, and its closest hit in every listed group
        auto next = cc::vector<cc::vector<i32>>::create_filled(count, {});
        auto const add = [&](isize from, symbol_id entry)
        {
            if (!is_valid(entry))
                return;
            for (auto const& t : traced_by(entry))
                if (!next[from].values().any([&](i32 r) { return r == t.ray; }))
                    next[from].push_back(t.ray);
        };
        for (auto r = isize(0); r < count; ++r)
        {
            add(r, out.at(pipeline.misses)[r]);
            for (auto const group : out.at(pipeline.hit_groups))
                add(r, out.at(out.pipelines[out.at(group).info].records)[r * 2]);
        }

        // CHK-332: the longest chain of traces, which a cycle has none of
        enum class mark : u8
        {
            unseen,
            open,
            done
        };
        auto marks = cc::vector<mark>::create_filled(count, mark::unseen);
        auto longest = cc::vector<i32>::create_filled(count, 1);
        auto is_cyclic = false;
        auto const visit = [&](auto const& self, i32 r) -> void
        {
            if (marks[r] == mark::done || is_cyclic)
                return;
            if (marks[r] == mark::open)
            {
                is_cyclic = true;
                auto const rays = out.at(out.at(out.at(pipeline.ray_set).type).members);
                report(diagnostic_kind::recursive_trace, file, where,
                       cc::format("a trace of {}.{} reaches a shader that traces it again",
                                  out.at(pipeline.ray_set).name, rays[r].name));
                return;
            }
            marks[r] = mark::open;
            for (auto const s : next[r])
            {
                self(self, s);
                longest[r] = cc::max(longest[r], longest[s] + 1);
            }
            marks[r] = mark::done;
        };
        // from every ray type, not only the raygen's: a host's closest hit may trace into a cycle no listed shader
        // reaches, and the declared depth would not bound it
        for (auto r = i32(0); r < i32(count); ++r)
            visit(visit, r);
        if (is_cyclic)
        {
            out.symbols.own(index_of(pipeline.symbol)).state = symbol_state::failed;
            continue;
        }
        auto depth = 0;
        for (auto const& t : traced_by(pipeline.raygen))
            depth = cc::max(depth, longest[t.ray]);
        if (!pipeline.has_host_hit_groups)
            pipeline.max_recursion_depth = cc::max(depth, 1);
        else if (depth > pipeline.max_recursion_depth)
            report(diagnostic_kind::invalid_pipeline, file, where,
                   cc::format("its listed shaders trace {} deep, past its max_recursion_depth of {}", depth,
                              pipeline.max_recursion_depth));
    }
}

void checker::compile_callables(symbol_id id)
{
    auto const file = out.at(id).file;
    auto const& ast = ast_of(file);
    auto const& p = ast.at(out.at(id).declaration).node.as<ast::pipeline_decl>();
    auto const fail_symbol = [&] { out.symbols.own(index_of(id)).state = symbol_state::failed; };
    auto is_failed = false;
    if (!p.is_short_form)
    {
        report(diagnostic_kind::invalid_pipeline, file, span_of(file, out.at(id).declaration),
               "a callables table lists its callables: `callables name = (f, g)`");
        return fail_symbol();
    }
    auto entries = cc::vector<symbol_id>();
    auto parameter = type_id::none;
    auto has_host = false;
    auto const elements = ast.at(p.stages);
    for (auto i = isize(0); i < elements.size(); ++i)
    {
        auto const& element = elements[i];
        auto const where = span_of(file, element.form);
        if (auto const* const dot = ast.at(element.value).node.try_as<ast::leading_dot>();
            dot != nullptr && text_of(file, dot->name) == "host")
        {
            // CHK-343: the host's callables follow the listed ones
            if (i != elements.size() - 1)
            {
                report(diagnostic_kind::invalid_pipeline, file, where, "`.host` stands last among the callables");
                is_failed = true;
            }
            has_host = true;
            continue;
        }
        auto const entry = ray_entry_named(file, element.value, stage::callable);
        if (!is_valid(entry))
        {
            is_failed = true;
            continue;
        }
        auto const taking = payload_of(entry);
        if (!is_valid(parameter))
            parameter = taking;
        else if (taking != parameter)
        {
            report(diagnostic_kind::invalid_pipeline, file, where,
                   cc::format("{} takes {}, and this table's callables take {}", out.at(entry).name,
                              out.name_of(taking), out.name_of(parameter)));
            is_failed = true;
        }
        entries.push_back(entry);
    }
    if (entries.empty() && !is_failed)
    {
        report(diagnostic_kind::invalid_pipeline, file, span_of(file, out.at(id).declaration),
               "a callables table lists at least one callable, which says what its callables take");
        is_failed = true;
    }
    if (is_failed)
        return fail_symbol();
    out.symbols.own(index_of(id)).info = i32(out.pipelines.size());
    out.pipelines.push_back({
        .symbol = id,
        .kind = pipeline_kind::callables,
        .records = {.first = u32(out.binding_lists.size()), .count = u32(entries.size())},
        .callable_parameter = parameter,
        .has_host_callables = has_host,
    });
    out.binding_lists.push_back_range(entries);
}

symbol_id checker::callables_named(i32 file, ast::expr_id expr)
{
    auto const* const n = ast::is_valid(expr) ? ast_of(file).at(expr).node.try_as<ast::name>() : nullptr;
    if (n == nullptr)
        return symbol_id::none;
    auto const* const found = seen_from(file, text_of(file, n->where));
    if (found == nullptr || found->empty() || out.at(found->front()).kind != symbol_kind::pipeline)
        return symbol_id::none;
    auto const table = found->front();
    if (!ast_of(out.at(table).file).at(out.at(table).declaration).node.as<ast::pipeline_decl>().is_callables)
        return symbol_id::none;
    return table;
}

type_id checker::check_callable_call(function_scope& scope,
                                     ast::expr_id id,
                                     ast::call const& call,
                                     ast::index const& index,
                                     symbol_id table)
{
    auto const file = scope.file;
    auto const& ast = ast_of(file);
    auto const where = span_of(file, id);
    set_target(file, index.object, {.kind = target_kind::symbol, .symbol = table});
    if (demand(table, file, where) != symbol_state::checked)
        return checked_module::error_type;
    auto const parameter = out.pipelines[out.at(table).info].callable_parameter;
    auto is_sound = true;
    auto const indices = ast.at(index.arguments);
    if (indices.size() != 1 || !indices[0].name.empty() || indices[0].is_splat)
    {
        report(diagnostic_kind::no_matching_overload, file, where, "a callable is picked by one int: `table[i](mut p)`");
        is_sound = false;
    }
    else
        is_sound = check_expected(scope, indices[0].value, type_of_builtin(builtins::k_int, file, where))
                != checked_module::error_type;
    // CHK-344: the parameter is the caller's place, of the type every callable of the table takes
    auto const arguments = ast.at(call.arguments);
    if (arguments.size() != 1 || !arguments[0].is_mut || !arguments[0].name.empty())
    {
        report(diagnostic_kind::no_matching_overload, file, where,
               cc::format("a callable takes one place of {}, handed over as `mut p`", out.name_of(parameter)));
        return checked_module::error_type;
    }
    auto const given = check_expr(scope, arguments[0].value);
    if (given != checked_module::error_type && given != parameter)
    {
        report(diagnostic_kind::type_mismatch, file, span_of(file, arguments[0].value),
               cc::format("{}'s callables take {}, and this is {}", out.at(table).name, out.name_of(parameter),
                          out.name_of(given)));
        is_sound = false;
    }
    else if (given != checked_module::error_type && !judge_place(scope, arguments[0].value, "a callable's parameter"))
        is_sound = false;
    if (!is_sound || given == checked_module::error_type)
        return checked_module::error_type;
    out.callable_calls.push_back({.file = file, .call = id, .table = table});
    return checked_module::void_type;
}

void checker::order_reached_modules()
{
    out.callable_tables = {};
    out.file_samplers = {};
    // Modules by name, the program's own first: a library file of the program's module is one of its files (CHK-346).
    // The names, and nothing of the order a check placed the modules in, decide the section and the samplers' indices.
    auto const program = i32(out.file_modules.size()) - 1;
    if (program < prelude_count)
        return;
    auto names = cc::vector<cc::string_view>();
    auto const module_of = [&](cc::string_view name) -> i32
    {
        for (auto i = i32(0); i < i32(names.size()); ++i)
            if (names[i] == name)
                return i;
        return -1;
    };
    names.push_back(out.file_modules[program]);
    for (auto f = prelude_count; f < program; ++f)
        if (module_of(out.file_modules[f]) < 0)
            names.push_back(out.file_modules[f]);
    // what each module's files `use`
    auto used = cc::vector<cc::vector<i32>>();
    for (auto i = isize(0); i < names.size(); ++i)
        used.push_back({});
    for (auto f = prelude_count; f <= program && f < i32(uses.size()); ++f)
    {
        auto const from = module_of(out.file_modules[f]);
        for (auto const& u : uses[f])
        {
            auto const to = u.module >= 0 && u.module < i32(modules.size()) ? module_of(modules[u.module]) : -1;
            if (to >= 0 && to != from && !used[from].values().any([&](i32 m) { return m == to; }))
                used[from].push_back(to);
        }
    }
    // the modules the program reaches; behind a layer of the whole library the others are checked too
    auto is_reached = cc::vector<u8>::create_filled(names.size(), 0);
    auto pending = cc::vector<i32>{0};
    while (!pending.empty())
    {
        auto const m = pending.back();
        pending.remove_back();
        if (is_reached[m] != 0)
            continue;
        is_reached[m] = 1;
        pending.push_back_range(cc::span<i32 const>(used[m]));
    }
    // every file-scope sampler of a module's file, its files in the library's order and the program's last, and each
    // file's in source order, which is the order of their symbols
    auto samplers = cc::vector<symbol_id>();
    for (auto i = isize(0); i < out.symbols.size(); ++i)
        if (out.symbols[i].kind == symbol_kind::sampler && out.symbols[i].file >= prelude_count
            && out.symbols[i].file <= program)
            samplers.push_back(symbol_id(i));
    cc::sort(cc::span<symbol_id>(samplers),
             [&](symbol_id a, symbol_id b)
             {
                 auto const fa = out.at(a).file;
                 auto const fb = out.at(b).file;
                 return fa != fb ? fa < fb : index_of(a) < index_of(b);
             });
    // Each module after those it uses; of those that may come next, the first by name.
    // The program's own module uses every other one it reaches, so it comes last.
    auto is_placed = cc::vector<u8>::create_filled(names.size(), 0);
    for (auto step = isize(0); step < names.size(); ++step)
    {
        auto best = -1;
        auto best_is_ready = false;
        for (auto m = i32(0); m < i32(names.size()); ++m)
        {
            if (is_reached[m] == 0 || is_placed[m] != 0)
                continue;
            auto const is_ready = used[m].values().all([&](i32 u) { return is_placed[u] != 0; });
            // a loop of `use`s was reported (CHK-349), and its modules still come in an order
            if (best < 0 || (is_ready && !best_is_ready) || (is_ready == best_is_ready && names[m] < names[best]))
            {
                best = m;
                best_is_ready = is_ready;
            }
        }
        if (best < 0)
            break;
        is_placed[best] = 1;
        // its tables in declaration order: its files as the check placed them, which is the library's order and the
        // program's file last, and each file's declarations in source order, which is the order of their symbols
        auto const first = out.callable_tables.size();
        for (auto const& p : out.pipelines)
            if (p.kind == pipeline_kind::callables && out.at(p.symbol).file >= prelude_count
                && out.file_modules[out.at(p.symbol).file] == names[best])
                out.callable_tables.push_back(p.symbol);
        cc::sort(cc::span<symbol_id>(out.callable_tables).subspan({.offset = first}),
                 [&](symbol_id a, symbol_id b)
                 {
                     auto const fa = out.at(a).file;
                     auto const fb = out.at(b).file;
                     return fa != fb ? fa < fb : index_of(a) < index_of(b);
                 });
        // EMIT-133: its samplers take the indices after those of the modules placed before it
        for (auto const s : samplers)
            if (out.file_modules[out.at(s).file] == names[best])
                out.file_samplers.push_back(s);
    }
}

void checker::judge_callables()
{
    // the host's callables follow the section's last table, so that is the one table that may take them
    auto const last = out.callable_tables.empty() ? symbol_id::none : out.callable_tables.back();
    for (auto const table : out.callable_tables)
        if (table != last && out.pipelines[out.at(table).info].has_host_callables)
            report(diagnostic_kind::invalid_pipeline, out.at(table).file,
                   span_of(out.at(table).file, out.at(table).declaration),
                   cc::format("{} takes the host's callables, so it is the last table of the program's callable "
                              "section: the host's follow every listed one",
                              out.at(table).name));
}
