#include <clean-core/common/utility.hh>
#include <clean-core/string/format.hh>
#include <shaped-graphics-language/check/impl/checker.hh>

using namespace sgl;
using namespace sgl::check;
using namespace sgl::check::impl;

namespace
{
constexpr auto error_type = checked_module::error_type;
constexpr auto void_type = checked_module::void_type;

/// What a list that holds `a` and then `b` ends in, where `b` only runs when `a` falls through.
flow then(flow a, flow b)
{
    return a == flow::falls_through ? b : a;
}

/// What two alternative lists end in together.
flow either(flow a, flow b)
{
    if (a == flow::falls_through || b == flow::falls_through)
        return flow::falls_through;
    return a == flow::unknown || b == flow::unknown ? flow::unknown : flow::exits;
}
} // namespace

// ---- lists and scopes -----------------------------------------------------------------------------------------------

flow checker::check_statements(function_scope& scope, ast::range_of<ast::stmt_id> statements)
{
    auto result = flow::falls_through;
    auto is_reported = false;
    auto const& ast = ast_of(scope.file);
    // CHK-555: a candidate loop stands among the statements of its query's `let`
    scope.blocks.push_back(statements);
    for (auto const s : ast.at(statements))
    {
        // A test never runs where it stands, so it is no code a jump in front of it makes unreachable.
        auto const* const d = ast.at(s).node.try_as<ast::decl_stmt>();
        auto const is_test
            = d != nullptr && ast::is_valid(d->declaration) && ast.at(d->declaration).node.is<ast::test_decl>();
        if (result == flow::exits && !is_reported && !is_test)
        {
            report(diagnostic_kind::unreachable_code, scope.file, span_of(scope.file, s), "");
            is_reported = true;
        }
        result = then(result, check_stmt(scope, s));
    }
    scope.blocks.remove_back();
    return result;
}

flow checker::check_nested(function_scope& scope, ast::body const& body)
{
    auto const visible = scope.locals.size();
    ++scope.depth;
    auto const result = check_statements(scope, body.statements);
    --scope.depth;
    scope.locals.resize_down_to(visible);
    return result;
}

symbol_id checker::local_constant_of(function_scope const& scope, ast::decl_id decl)
{
    for (auto const& c : local_constants)
        if (c.file == scope.file && c.declaration == decl)
            return c.symbol;
    auto const& node = ast_of(scope.file).at(decl).node.as<ast::const_decl>();
    auto const symbol = symbol_id(out.symbols.size());
    out.symbols.push_back({.file = scope.file,
                           .declaration = decl,
                           .kind = symbol_kind::constant,
                           .name = cc::string(text_of(scope.file, node.name))});
    auto visible = cc::vector<local_name>();
    for (auto const& l : scope.locals)
        if (l.where.kind == target_kind::symbol)
            visible.push_back(l);
    local_constants.push_back({.file = scope.file, .declaration = decl, .symbol = symbol, .visible = cc::move(visible)});
    return symbol;
}

void checker::declare_local(function_scope& scope, local_name local)
{
    // CHK-53: a later local shadows every earlier local and parameter of its name, and lookup finds the newest.
    // It is a local of its own, so a later pass mints it a name of its own too.
    local.depth = scope.depth;
    scope.locals.push_back(local);
}

// ---- statements -----------------------------------------------------------------------------------------------------

void checker::check_message(function_scope& scope, ast::expr_id message, bool takes_value)
{
    auto const file = scope.file;
    auto const& ast = ast_of(file);
    auto const* const literal = ast.at(message).node.try_as<ast::literal>();
    if (literal == nullptr || literal->kind != ast::literal_kind::quoted)
    {
        // `print total` prints the one value as it is
        if (takes_value)
        {
            // CHK-554: a print records values, and a query or a candidate is none
            if (auto const type = check_expr(scope, message); type != error_type && is_query_kind(out.at(type).kind))
                report(diagnostic_kind::query_escapes, file, span_of(file, message),
                       cc::format("a print records values, and {} is none", out.name_of(type)));
        }
        else
            unsupported(file, span_of(file, message), "an assert message that is no quoted literal");
        return;
    }
    // a message is no value, so it takes no type of its own: strings are not first class
    for (auto const part : ast.at(literal->interpolations))
    {
        auto const type = check_expr(scope, part);
        if (type != error_type && is_query_kind(out.at(type).kind))
            report(diagnostic_kind::query_escapes, file, span_of(file, part),
                   cc::format("a message interpolates a value, and {} is none", out.name_of(type)));
        else if (type != error_type && !is_printable(type))
            report(diagnostic_kind::type_mismatch, file, span_of(file, part),
                   cc::format("a message interpolates a scalar, a plain vector or an enum, and this is {}",
                              out.name_of(type)));
    }
}

flow checker::check_stmt(function_scope& scope, ast::stmt_id stmt)
{
    auto const file = scope.file;
    auto const& ast = ast_of(file);
    auto const& s = ast.at(stmt);
    auto const where = span_of(file, stmt);
    // CHK-389: a `for` may be unrolled, CHK-528: a `for` and a `while` may be bounded, and no other statement takes one
    cc::string_view const for_attributes[] = {"unroll", "max_iterations"};
    cc::string_view const while_attributes[] = {"max_iterations"};
    // CHK-538: a let states how the array it holds is indexed
    cc::string_view const let_attributes[] = {"indexed"};
    if (s.node.is<ast::for_stmt>())
        judge_attributes(file, s.attributes, for_attributes, "a for");
    else if (s.node.is<ast::while_stmt>())
        judge_attributes(file, s.attributes, while_attributes, "a while");
    else if (s.node.is<ast::let_stmt>())
        judge_attributes(file, s.attributes, let_attributes, "a let");
    else
        judge_attributes(file, s.attributes, {}, "a statement");
    if (auto const* const a = find_attribute(file, s.attributes, "max_iterations");
        a != nullptr && (s.node.is<ast::for_stmt>() || s.node.is<ast::while_stmt>()))
    {
        auto const arguments = ast.at(a->arguments);
        auto const value = arguments.size() == 1 && arguments[0].name.empty() && ast::is_valid(arguments[0].value)
                             ? constant_count(file, arguments[0].value, &scope)
                             : cc::optional<i32>();
        if (value.has_value() && value.value() >= 1)
            set_type(file, arguments[0].value, type_of_builtin(builtins::k_int, file, a->name));
        else
            report(diagnostic_kind::invalid_constant_argument, file, a->name,
                   "@max_iterations takes an int constant of at least 1, a literal or a `const`, as in "
                   "@max_iterations(64)");
    }
    // CHK-414: `@unroll(false)` keeps a loop a loop, and CHK-578: a count of at least 2 unrolls it in part
    if (auto const* const a = find_attribute(file, s.attributes, "unroll");
        a != nullptr && sgl::is_valid(a->list) && s.node.is<ast::for_stmt>())
    {
        auto const arguments = ast.at(a->arguments);
        auto const is_one = arguments.size() == 1 && arguments[0].name.empty() && ast::is_valid(arguments[0].value);
        auto const is_false = is_one && text_of(file, span_of(file, arguments[0].value)) == "false";
        auto const count = is_one && !is_false ? constant_count(file, arguments[0].value, &scope) : cc::optional<i32>();
        if (count.has_value() && count.value() >= 2)
            set_type(file, arguments[0].value, type_of_builtin(builtins::k_int, file, a->name));
        else if (!is_false)
            report(diagnostic_kind::invalid_constant_argument, file, a->name,
                   "@unroll takes `false`, or a count that is an int constant of at least 2, a literal or a `const`, "
                   "as in @unroll(4)");
    }
    // CHK-427: a body in a target's own text is checked where its function's body is planned, and ends it
    if (auto const text = target_text_flow(file, stmt); text.has_value())
        return text.value();

    auto result = flow::falls_through;
    s.node.visit(
        [&](ast::let_stmt const& let) { check_let(scope, stmt, let); }, [&](ast::assign_stmt const& assign)
        { check_assign(scope, stmt, assign); }, [&](ast::if_stmt const& chain) { result = check_if(scope, chain); },
        [&](ast::for_stmt const& loop) { check_for(scope, stmt, loop); },
        [&](ast::while_stmt const& loop)
        {
            check_condition(scope, loop.condition);
            scope.loops.push_back({});
            // CHK-542: the body runs where its condition holds, which is what it may know of a name
            auto const visible = scope.locals.size();
            narrow(scope, narrowings_of(scope, loop.condition, true));
            // A `while` ends when its condition says so, whatever the condition is, so what follows it is reachable.
            (void)check_nested(scope, loop.body);
            scope.locals.resize_down_to(visible);
            scope.loops.remove_back();
        },
        // CHK-420: its own scope, whose locals end with it; what it returns or leaves is what the statement does
        [&](ast::scope_stmt const& block) { result = check_nested(scope, block.body); },
        [&](ast::print_stmt const& print) { check_message(scope, print.message, true); },
        [&](ast::expr_stmt const& e)
        {
            if (!ast::is_valid(e.value))
                return;
            auto const& value = ast.at(e.value);
            if (auto const* const r = value.node.try_as<ast::return_expr>())
            {
                check_return(scope, where, r->value);
                result = flow::exits;
            }
            else if (auto const* const b = value.node.try_as<ast::break_expr>())
            {
                check_break(scope, where, b->value);
                result = flow::exits;
            }
            else if (value.node.is<ast::continue_expr>() || value.node.is<ast::discard_expr>())
                result = flow::exits;
            else if (auto const* const y = value.node.try_as<ast::yield_expr>())
            {
                check_yield(scope, where, y->value);
                result = flow::exits;
            }
            else if (auto const* const c = value.node.try_as<ast::case_expr>())
                set_type(file, e.value, check_case(scope, e.value, *c, false, &result));
            else if (auto const* const i = value.node.try_as<ast::if_expr>())
                set_type(file, e.value, check_if_value(scope, *i, false, &result));
            else if (auto const* const loop = value.node.try_as<ast::loop_expr>())
            {
                auto has_break = false;
                set_type(file, e.value, check_loop(scope, e.value, *loop, false, has_break));
                result = has_break ? flow::falls_through : flow::exits;
            }
            else
            {
                // A call is evaluated and its value dropped: it may have been written for its effect.
                // Whether a PURE one is worth a statement is the AST pass's `no-effect` warning, and no business of this pass.
                auto const type = check_expr(scope, e.value);
                auto const* const call = value.node.try_as<ast::call>();
                auto const is_application = call != nullptr
                                         && (call->spelling == ast::call_spelling::paren
                                             || call->spelling == ast::call_spelling::juxtaposition);
                // CHK-225: in a test a line of type bool is a check; the AST pass left every other line to this one.
                if (scope.is_test && type == type_of_builtin(builtins::k_bool, file, where))
                    return;
                if (scope.is_test && !is_application && type != error_type && type != void_type)
                    report(diagnostic_kind::no_effect, file, where, "");
                else if (type != error_type && type != void_type && call == nullptr)
                    unsupported(file, where, "an expression statement");
            }
        },
        [&](ast::assert_stmt const& a)
        {
            // CHK-227: a bool condition; the run stops where it is false, and a target writes nothing of it
            check_condition(scope, a.condition);
            if (ast::is_valid(a.message))
                check_message(scope, a.message, false);
            // CHK-542: what follows an assert runs where its condition held
            narrow(scope, narrowings_of(scope, a.condition, true));
        },
        [&](ast::decl_stmt const& d)
        {
            // CHK-224: a test in a function body is checked on its own, with the function's names visible and unusable
            if (ast::is_valid(d.declaration) && ast.at(d.declaration).node.is<ast::test_decl>())
            {
                // one inside another test was reported by the AST pass
                if (!scope.is_test)
                    add_test(file, d.declaration, cc::format("fun {}", out.at(scope.function).name), &scope);
                return;
            }
            // CHK-262: a body's `require` stands among its own lines; a block of its own is not carried yet
            if (auto const* const r
                = ast::is_valid(d.declaration) ? ast.at(d.declaration).node.try_as<ast::require_decl>() : nullptr)
            {
                judge_attributes(file, ast.at(d.declaration).attributes, {}, "a require");
                if (scope.depth > 0)
                    unsupported(file, where, "a `require` inside a block");
                else
                    read_require(file, *r, require_scope::body, scope.function);
                return;
            }
            // CHK-413: a function's own `const` is computed as a file-scope one is, and named from its line on
            if (auto const* const c
                = ast::is_valid(d.declaration) ? ast.at(d.declaration).node.try_as<ast::const_decl>() : nullptr)
            {
                judge_attributes(file, ast.at(d.declaration).attributes, {}, "a const in a function");
                if (c->name.empty())
                    return;
                auto const symbol = local_constant_of(scope, d.declaration);
                auto const state = demand(symbol, file, c->name);
                declare_local(scope, {.name = text_of(file, c->name),
                                      .where = {.kind = target_kind::symbol, .symbol = symbol},
                                      .type = state == symbol_state::checked ? out.at(symbol).type : error_type});
                return;
            }
            // CHK-347: a `use` binds its name for the whole file, and a body is not where a file's lines go
            auto const is_use = ast::is_valid(d.declaration) && ast.at(d.declaration).node.is<ast::use_decl>();
            unsupported(file, where, is_use ? "`use` inside a function" : "a declaration inside a function");
        },
        [&](ast::invalid_stmt const&) { result = flow::unknown; });
    return result;
}

void checker::check_let(function_scope& scope, ast::stmt_id id, ast::let_stmt const& let)
{
    auto const file = scope.file;
    auto const& ast = ast_of(file);
    auto const where = span_of(file, id);

    auto type = error_type;
    // CHK-55: a value assigned later needs a local that may be assigned, and a type nothing else would give it
    if (!ast::is_valid(let.value) && !let.is_mut)
        unsupported(file, where, "a let without a value that is no `let mut`, which nothing could assign");
    else if (!ast::is_valid(let.value) && !ast::is_valid(let.type))
        unsupported(file, where, "a let without a value or a written type: `let mut x: float`");
    // CHK-536: the value is handed to the let as an argument is to a parameter, and so is what each arm of a choice gives
    auto const handed_before = handed.size();
    if (ast::is_valid(let.value))
        hand_arm_values(file, let.value);
    // CHK-541: `let g: material.glass = v` holds values of those cases alone
    auto written_cases = u32(0);
    // CHK-82: a written type is expected of the value, which a literal converts to
    if (ast::is_valid(let.type))
    {
        accepts_cases = &written_cases;
        type = resolve_value_type(file, let.type, &scope, true);
        accepts_cases = nullptr;
        // CHK-341: the prelude's `undefined()` has the type written of the `let mut` it stands in
        auto const* const call = ast::is_valid(let.value) ? ast.at(let.value).node.try_as<ast::call>() : nullptr;
        if (call != nullptr && let.is_mut && is_prelude_file(file) && is_named(file, call->callee, "undefined")
            && ast.at(call->arguments).empty())
            set_target(file, let.value, {.kind = target_kind::undefined_value});
        else if (ast::is_valid(let.value))
            (void)check_expected(scope, let.value, type);
        if (ast::is_valid(let.value))
            judge_cases(file, span_of(file, let.value), type, cases_of(file, let.value, type), written_cases);
    }
    else if (ast::is_valid(let.value))
        type = check_expr(scope, let.value);
    while (handed.size() > handed_before)
        handed.remove_back();

    // CHK-297: handed over, an atomic passed its judgment, and no let holds one
    if (type != error_type && out.at(type).kind == type_kind::atomic && ast::is_valid(let.value))
    {
        report(diagnostic_kind::wrong_kind_of_name, file, span_of(file, let.value),
               "an atomic is read by `.load()` and written by `.store(v)` or one of its updates, and is never a value");
        type = error_type;
    }
    // CHK-536: every use of a resource's let must be one binding member, or one element of a binding array
    if (type != error_type && is_resource(out.at(type).kind))
    {
        auto const* const value = ast::is_valid(let.value) ? &ast.at(let.value).node : nullptr;
        auto const is_one
            = value == nullptr || value->is<ast::name>() || value->is<ast::member>() || value->is<ast::index>();
        if (let.is_mut)
        {
            report(diagnostic_kind::wrong_kind_of_name, file, where,
                   cc::format("a `let mut` of {}, which could be assigned another: a let names one resource, so write "
                              "`let`",
                              out.name_of(type)));
            type = error_type;
        }
        else if (!is_one)
        {
            report(diagnostic_kind::wrong_kind_of_name, file, span_of(file, let.value),
                   cc::format("{} chosen at run time, where a let names one binding member or one element of a binding "
                              "array; branch around its uses instead",
                              out.name_of(type)));
            type = error_type;
        }
    }

    if (auto const* const a = find_attribute(file, ast.at(id).attributes, "indexed"))
        judge_indexed(file, *a, type);
    // CHK-554: a query is the `let` of its `world.query`, and a candidate no let's at all
    if (!judge_query_let(scope, id, let, type))
        type = error_type;

    if (!ast::is_valid(let.pattern))
        return;
    // CHK-55: `let _ = v` evaluates `v` and binds nothing
    if (ast.at(let.pattern).node.is<ast::wildcard>())
    {
        if (let.is_mut)
            report(diagnostic_kind::wrong_kind_of_name, file, span_of(file, let.pattern),
                   "`let mut _` binds nothing that could be assigned; `let _ = v` discards a value");
        else if (!ast::is_valid(let.value))
            report(diagnostic_kind::wrong_kind_of_name, file, span_of(file, let.pattern),
                   "`let _` discards a value, and this one has none");
        return;
    }
    auto const* const n = ast.at(let.pattern).node.try_as<ast::name>();
    if (n == nullptr)
    {
        if (!ast.at(let.pattern).node.is<ast::invalid_expr>())
            unsupported(file, span_of(file, let.pattern), "a pattern in let");
        return;
    }

    auto const self = target{.kind = target_kind::local, .index = i32(id)};
    // CHK-434: a hit object is a let of the trace_hit that gave it, so its invocation knows the payload's type
    if (type != error_type && out.name_of(type) == "hit_object" && out.builtin_type_of(type) != nullptr)
    {
        auto const* const traced = [&]() -> ray_trace const*
        {
            for (auto const& t : out.ray_traces)
                if (t.file == file && t.call == let.value && t.kind == ray_trace_kind::hit_object)
                    return &t;
            return nullptr;
        }();
        if (traced == nullptr || let.is_mut)
            unsupported(file, where,
                        let.is_mut ? "a `let mut` of a hit object, which nothing could assign"
                                   : "a hit object that is no `let h = trace_hit(…)`");
        else
            hit_lets.push_back({.file = file, .statement = i32(id), .set = traced->set, .ray = traced->ray});
    }
    set_type(file, let.pattern, type);
    set_target(file, let.pattern, self);
    judge_shadowing(file, text_of(file, n->where), n->where);
    // only now: the value of `let x = x` does not see the `x` it declares
    // CHK-542: a written type says what the local holds; without one a let that is no `mut` keeps what its value is
    // known to be, and a `let mut` holds any case
    auto const known = ast::is_valid(let.type)                 ? written_cases
                     : !let.is_mut && ast::is_valid(let.value) ? cases_of(file, let.value, type)
                                                               : u32(0);
    declare_local(scope, {.name = text_of(file, n->where),
                          .where = self,
                          .type = type,
                          .is_mut = let.is_mut,
                          .cases = type != error_type && out.at(type).has_cases() && known != out.at(type).every_leaf()
                                     ? known
                                     : u32(0)});
}

sgl::check::local_indexing checker::indexing_of(i32 file, ast::attribute const* a) const
{
    if (a == nullptr)
        return local_indexing::unstated;
    auto const arguments = ast_of(file).at(a->arguments);
    auto const* const dot = arguments.size() == 1 && arguments[0].name.empty() && !arguments[0].is_splat
                                 && ast::is_valid(arguments[0].value)
                              ? ast_of(file).at(arguments[0].value).node.try_as<ast::leading_dot>()
                              : nullptr;
    auto const how = dot != nullptr ? text_of(file, dot->name) : cc::string_view();
    if (how == "select")
        return local_indexing::select;
    if (how == "memory")
        return local_indexing::memory;
    return local_indexing::unstated;
}

bool checker::is_selectable_element(type_id type) const
{
    auto const& t = out.at(type);
    if (t.kind == type_kind::enumeration)
        return true;
    if (t.kind != type_kind::structure)
        return false;
    if (auto const* const builtin = out.builtin_type_of(type))
        return builtin->leaf_count > 0;
    for (auto const& member : out.at(t.members))
    {
        auto const* const builtin = out.builtin_type_of(member.type);
        if (out.at(member.type).kind != type_kind::enumeration && (builtin == nullptr || builtin->leaf_count <= 0))
            return false;
    }
    return true;
}

void checker::judge_indexed(i32 file, ast::attribute const& a, type_id type)
{
    auto const how = indexing_of(file, &a);
    if (how == local_indexing::unstated)
    {
        report(diagnostic_kind::invalid_attribute_arguments, file, a.name,
               "@indexed states how a local array indexed at run time is held: `@indexed(.select)` or "
               "`@indexed(.memory)`");
        return;
    }
    if (type == error_type)
        return;
    auto const& t = out.at(type);
    if (t.kind != type_kind::array)
    {
        report(diagnostic_kind::wrong_kind_of_name, file, a.name,
               cc::format("@indexed states how a local array is held, and this let holds {}", out.name_of(type)));
        return;
    }
    if (how != local_indexing::select)
        return;
    if (out.at(t.element).kind == type_kind::array)
        report(diagnostic_kind::invalid_attribute_arguments, file, a.name,
               cc::format("@indexed(.select) keeps one local per element of a one-dimensional array, and {} is an "
                          "array of arrays: keep it `@indexed(.memory)`",
                          out.name_of(type)));
    else if (t.count > k_max_selected_elements)
        report(diagnostic_kind::invalid_attribute_arguments, file, a.name,
               cc::format("@indexed(.select) chooses among at most {} elements, and {} has {}: keep it "
                          "`@indexed(.memory)`",
                          k_max_selected_elements, out.name_of(type), t.count));
    else if (!is_selectable_element(t.element))
        report(diagnostic_kind::invalid_attribute_arguments, file, a.name,
               cc::format("@indexed(.select) keeps elements that are scalars, vectors, matrices, enums or structs of "
                          "them, and {} is none: keep it `@indexed(.memory)`",
                          out.name_of(t.element)));
}

void checker::hand_arm_values(i32 file, ast::expr_id value)
{
    handed.push_back(value);
    auto const& ast = ast_of(file);
    auto const hand = [&](ast::body const& b)
    {
        if (ast::is_valid(b.value))
            hand_arm_values(file, b.value);
    };
    if (auto const* const chain = ast.at(value).node.try_as<ast::if_expr>())
        for (auto const& branch : ast.at(chain->branches))
            hand(branch.then);
    if (auto const* const choice = ast.at(value).node.try_as<ast::case_expr>())
        for (auto const& arm : ast.at(choice->arms))
            hand(arm.result);
}

bool checker::judge_place(function_scope& scope, ast::expr_id expr, cc::string_view what, cc::string* quiet_why)
{
    auto const file = scope.file;
    auto const& ast = ast_of(file);
    auto const refuse = [&](source_span where, cc::string_view why)
    {
        if (quiet_why != nullptr)
            *quiet_why = cc::string(why);
        else
            report(diagnostic_kind::not_assignable, file, where,
                   what.empty() ? cc::string(why) : cc::format("{}: {}", what, why));
        return false;
    };

    auto const is_image_texel = [&](ast::index const& indexed)
    {
        auto const object = tables_of(file).type_at(indexed.object);
        return object != type_id::none && out.at(object).kind == type_kind::image;
    };
    // CHK-367: a texel is stored whole by an assignment, so neither a member of one nor a call writes through it
    for (auto at = expr; ast::is_valid(at);)
    {
        auto const& node = ast.at(at).node;
        if (auto const* const m = node.try_as<ast::member>())
        {
            at = m->object;
            continue;
        }
        auto const* const texel = node.try_as<ast::index>();
        if (texel == nullptr || !is_image_texel(*texel))
            break;
        if (at != expr)
            return refuse(span_of(file, expr), "a texel is stored whole, so a part of one is no place: load it, change "
                                               "it, and store it again");
        if (!what.empty())
            return refuse(span_of(file, expr), "a texel is stored by an assignment, and no call writes through one");
        break;
    }

    // CHK-352: a swizzle, and a field of one, is a place where its operand is one and its letters are distinct
    auto operand = expr;
    while (ast::is_valid(operand))
    {
        auto const* const m = ast.at(operand).node.try_as<ast::member>();
        if (m == nullptr)
            break;
        auto const& t = tables_of(file).target_at(operand);
        auto const is_swizzle = t.kind == target_kind::swizzle;
        if (!is_swizzle
            && (t.kind != target_kind::field || !ast::is_valid(m->object)
                || tables_of(file).target_at(m->object).kind != target_kind::swizzle))
            break;
        if (is_swizzle && swizzle::unpacked(t.index).has_repeats())
            return refuse(span_of(file, expr), cc::format("{} names a field twice, and a swizzle that does is no place",
                                                          text_of(file, span_of(file, operand))));
        operand = m->object;
    }
    if (operand != expr)
    {
        // a mut argument is the caller's place, named again wherever the body names it, as an assignment's target is;
        // a payload and a callable's parameter are a value handed to the trace whole
        // a struct of the program reads its swizzle as a new value, which no body could write through
        auto const operand_type = tables_of(file).type_at(operand);
        if (what == "a mut argument" && operand_type != type_id::none && out.at(operand_type).kind != type_kind::error
            && out.builtin_type_of(operand_type) == nullptr)
        {
            if (quiet_why != nullptr)
                *quiet_why = "a swizzle of a struct of the program as a mut argument is not supported yet";
            else
                unsupported(file, span_of(file, expr), "a swizzle of a struct of the program as a mut argument");
            return false;
        }
        if (!what.empty() && what != "a mut argument")
        {
            if (quiet_why != nullptr)
                *quiet_why = cc::format("a swizzle as {} is not supported yet", what);
            else
                unsupported(file, span_of(file, expr), cc::format("a swizzle as {}", what));
            return false;
        }
        return judge_place(scope, operand, what, quiet_why);
    }

    // An array element is part of the local that holds it, and a buffer element is a place of its own.
    auto const kind_of_object = [&](ast::index const& indexed)
    {
        auto const object = tables_of(file).type_at(indexed.object);
        return object != type_id::none ? out.at(object).kind : type_kind::error;
    };

    // A buffer element is a place of its own: `work.dst[i] = v`, and only where the buffer is `mut`.
    auto const* indexed = ast::is_valid(expr) ? ast.at(expr).node.try_as<ast::index>() : nullptr;
    if (indexed != nullptr && kind_of_object(*indexed) == type_kind::array)
        indexed = nullptr;
    if (indexed != nullptr)
    {
        auto const object = tables_of(file).type_at(indexed->object);
        // What it is when it is no buffer at all was reported by `check_index`.
        if (object != type_id::none && out.at(object).kind == type_kind::buffer && !out.at(object).is_mut)
            return refuse(span_of(file, expr), "this buffer is read-only; `mut buffer[T]` declares one a shader "
                                               "writes");
        return true;
    }

    // The place is otherwise a mutable local, or a field or an element of one at any depth; a property is read-only
    // (CHK-236), and so is an array's length (CHK-288).
    auto root = expr;
    auto property = ast::expr_id::none;
    while (ast::is_valid(root))
    {
        auto const& node = ast.at(root).node;
        if (auto const* const element = node.try_as<ast::index>();
            element != nullptr && kind_of_object(*element) == type_kind::array)
        {
            root = element->object;
            continue;
        }
        if (!node.is<ast::member>())
            break;
        auto const kind = tables_of(file).target_at(root).kind;
        if ((kind == target_kind::overload || kind == target_kind::array_length) && !ast::is_valid(property))
            property = root;
        // CHK-543: a part of a field of a case is assigned through its field, decoded and encoded again, which no
        // body handed it as a place could do
        if (kind == target_kind::variant_field && root != expr && !what.empty())
        {
            if (quiet_why != nullptr)
                *quiet_why = cc::format("a part of a field of a case as {} is not supported yet", what);
            else
                unsupported(file, span_of(file, expr), cc::format("a part of a field of a case as {}", what));
            return false;
        }
        // CHK-546: a field a `@when` reads says which case the value is, which an assignment would change under it
        if (auto const& t = tables_of(file).target_at(root);
            (kind == target_kind::field || kind == target_kind::variant_field) && is_valid(t.symbol)
            && is_valid(out.at(t.symbol).type) && out.at(out.at(t.symbol).type).has_cases())
        {
            auto const& owner = out.at(out.at(t.symbol).type);
            auto const& member
                = kind == target_kind::field ? out.at(owner.members)[t.index] : out.at(owner.variant_fields)[t.index];
            if (member.is_discriminant)
                return refuse(span_of(file, expr), cc::format("{} says which case a {} is, as a @when reads it, so "
                                                              "only a whole value "
                                                              "assigned changes it",
                                                              member.name, out.name_of(out.at(t.symbol).type)));
        }
        root = node.as<ast::member>().object;
    }
    if (ast::is_valid(property))
        return refuse(span_of(file, expr), tables_of(file).target_at(property).kind == target_kind::array_length
                                               ? cc::string("an array's length is part of its type, and never assigned")
                                               : cc::format("{} is a property, which is read-only",
                                                            text_of(file, ast.at(property).node.as<ast::member>().name)));
    if (!ast::is_valid(root))
        return true;

    auto const* const n = ast.at(root).node.try_as<ast::name>();
    auto const& named = tables_of(file).target_at(root);
    auto const* local = static_cast<local_name const*>(nullptr);
    for (auto const& l : scope.locals)
        if (n != nullptr && l.where == named)
            local = &l;
    auto const target_where = span_of(file, expr);
    if (n == nullptr || (local == nullptr && named.kind != target_kind::symbol))
        return refuse(target_where, what.empty() ? "only a local, or a member of one, is assigned"
                                                 : "only a local, or a member of one, is a place");
    if (local == nullptr)
    {
        // CHK-292: workgroup memory is the one binding a shader writes
        if (!is_workgroup_binding(named.symbol))
            return refuse(target_where,
                          cc::format("{} is a binding the host fills, which no shader writes", text_of(file, n->where)));
        return true;
    }
    if (local->where.kind == target_kind::parameter && !local->is_mut)
        return refuse(target_where, cc::format("{} is a parameter, which is a value; `p: mut T` declares one the "
                                               "caller hands its place to",
                                               local->name));
    if (local->where.kind != target_kind::parameter && !local->is_mut)
        return refuse(target_where,
                      cc::format("{} is immutable; `let mut` declares a local an assignment may name", local->name));
    return true;
}

void checker::check_assign(function_scope& scope, ast::stmt_id id, ast::assign_stmt const& assign)
{
    auto const file = scope.file;
    auto const& ast = ast_of(file);
    auto const where = span_of(file, id);

    // CHK-536: a name of a resource stands for one binding member, which no assignment makes another
    if (auto const* const n = ast::is_valid(assign.target) ? ast.at(assign.target).node.try_as<ast::name>() : nullptr)
        if (auto const* const local = scope.find_local(text_of(file, n->where));
            local != nullptr && local->type != error_type && is_resource(out.at(local->type).kind))
        {
            report(diagnostic_kind::not_assignable, file, span_of(file, assign.target),
                   cc::format("{} names {}, the one resource it was given, and no assignment gives it another",
                              text_of(file, n->where), out.name_of(local->type)));
            return;
        }

    auto const is_plain = sgl::is_valid(assign.op) && text_of(file, file_of(file).at(assign.op).where) == "=";
    // CHK-367: a texel as the place is a `store`, which `check_texel` leaves for the value to complete
    assigned = assign.target;
    is_compound_assigned = !is_plain;
    texel_place = ast::expr_id::none;
    auto const place = check_expr(scope, assign.target);
    assigned = ast::expr_id::none;
    auto const is_texel = ast::is_valid(texel_place);
    // CHK-82: a plain assignment expects the place's type of its value, which a literal converts to
    auto const value = is_plain && place != error_type ? check_expected(scope, assign.value, place)
                                                       : check_expr(scope, assign.value);

    if (place != error_type)
        (void)judge_place(scope, assign.target, {});

    if (place == error_type || value == error_type || !sgl::is_valid(assign.op))
    {
        texel_place = ast::expr_id::none;
        return;
    }

    auto const op = text_of(file, file_of(file).at(assign.op).where);
    if (op == "=")
    {
        if (is_texel)
            check_texel_store(scope, assign.value, place);
        // CHK-549: a field with a range holds a value in it
        if (auto const& t = tables_of(file).target_at(assign.target);
            (t.kind == target_kind::field || t.kind == target_kind::variant_field) && is_valid(t.symbol))
        {
            auto const& owner = out.at(out.at(t.symbol).type);
            auto const& member
                = t.kind == target_kind::field ? out.at(owner.members)[t.index] : out.at(owner.variant_fields)[t.index];
            if (member.has_range)
                judge_range(file, assign.value, member);
        }
        // CHK-541: a local of some cases takes a value of them alone
        if (auto const* const n = ast.at(assign.target).node.try_as<ast::name>())
            if (auto const* const local = scope.find_local(text_of(file, n->where)); local != nullptr && local->cases != 0)
                judge_cases(file, span_of(file, assign.value), place, cases_of(file, assign.value, place), local->cases);
        return;
    }

    // `x += v` is `x = x + v`: the operator resolves like any other, and its result has to fit the place again.
    auto const spelling = op.subview({.offset = 0, .size = op.size() - 1});
    type_id const types[] = {place, value};
    ast::expr_id const operands[] = {assign.target, assign.value};
    auto const chosen = resolve_operator(file, where, spelling, types, operands);
    if (!is_valid(chosen))
        return;
    auto const result = out.functions[out.at(chosen).info].result;
    if (result != place)
        report(diagnostic_kind::type_mismatch, file, where,
               cc::format("{} {} {} is {}, and the place is {}", out.name_of(place), spelling, out.name_of(value),
                          out.name_of(result), out.name_of(place)));
    else if (is_texel)
        check_texel_store(scope, assign.value, place);
    texel_place = ast::expr_id::none;
}

void checker::check_condition(function_scope& scope, ast::expr_id condition)
{
    auto const type = check_expr(scope, condition);
    auto const expected = type == error_type ? error_type : type_of_builtin(builtins::k_bool, scope.file, {});
    if (type != error_type && expected != error_type && type != expected)
        report(diagnostic_kind::type_mismatch, scope.file, span_of(scope.file, condition),
               cc::format("a condition is a bool, got {}", out.name_of(type)));
}

flow checker::check_if(function_scope& scope, ast::if_stmt const& chain)
{
    auto const branches = ast_of(scope.file).at(chain.branches);
    auto result = flow::exits;
    auto has_else = false;
    // CHK-542: a branch runs where its condition holds and every one before it failed, and what follows the chain is
    // what every path that reaches it agrees on
    auto const visible = scope.locals.size();
    auto failed = cc::vector<narrowing>();
    auto reaching = cc::vector<cc::vector<narrowing>>();
    auto const over = [](cc::vector<narrowing> base, cc::span<narrowing const> later)
    {
        for (auto const& l : later)
        {
            auto replaced = false;
            for (auto& b : base)
                if (b.name == l.name)
                {
                    b.cases = l.cases;
                    replaced = true;
                }
            if (!replaced)
                base.push_back(l);
        }
        return base;
    };
    for (auto const& branch : branches)
    {
        auto known = cc::optional<bool>(true);
        auto holds = cc::vector<narrowing>();
        auto fails = cc::vector<narrowing>();
        if (ast::is_valid(branch.condition))
        {
            check_condition(scope, branch.condition);
            known = chain.is_const ? known_condition(scope.file, branch.condition) : cc::nullopt;
            if (!chain.is_const)
            {
                holds = narrowings_of(scope, branch.condition, true);
                fails = narrowings_of(scope, branch.condition, false);
            }
        }
        else
            has_else = true;
        // CHK-430: a branch a condition rules out whatever the compile is, as an instance's parameters do, is
        // never checked; one it takes is the chain, and nothing after it is checked either.
        // What follows a decided chain serves the instances that take another branch, so it is never unreachable.
        if (known.has_value() && !known.value())
            continue;
        auto const before = scope.locals.size();
        narrow(scope, holds);
        auto const taken = check_nested(scope, branch.then);
        scope.locals.resize_down_to(before);
        if (chain.is_const && known.has_value() && ast::is_valid(branch.condition))
        {
            scope.locals.resize_down_to(visible);
            return taken == flow::exits ? flow::unknown : taken;
        }
        if (taken != flow::exits)
            reaching.push_back(over(failed, holds));
        result = either(result, taken);
        narrow(scope, fails);
        failed = over(cc::move(failed), fails);
    }
    scope.locals.resize_down_to(visible);
    // Without an `else` the chain can be skipped whole.
    if (!has_else)
        reaching.push_back(failed);
    if (!chain.is_const)
        narrow(scope, join(reaching));
    return has_else ? result : flow::falls_through;
}

checker::range_walk checker::range_walk_of(i32 file, ast::expr_id iterable) const
{
    auto const& ast = ast_of(file);
    auto result = range_walk();
    auto e = iterable;
    while (ast::is_valid(e))
    {
        auto const& node = ast.at(e).node;
        if (auto const* const r = node.try_as<ast::range>())
        {
            result.range = r;
            break;
        }
        if (auto const* const m = node.try_as<ast::member>(); m != nullptr && text_of(file, m->name) == "reversed")
        {
            result.steps.insert_at(0, ast::expr_id::none);
            e = m->object;
            continue;
        }
        auto const* const call = node.try_as<ast::call>();
        auto const* const callee
            = call != nullptr && ast::is_valid(call->callee) ? ast.at(call->callee).node.try_as<ast::member>() : nullptr;
        if (callee == nullptr || text_of(file, callee->name) != "by" || ast.at(call->arguments).size() != 1
            || !ast.at(call->arguments)[0].name.empty() || ast.at(call->arguments)[0].is_splat)
            return {};
        result.steps.insert_at(0, ast.at(call->arguments)[0].value);
        e = callee->object;
    }
    return result.range != nullptr ? result : range_walk();
}

void checker::check_for(function_scope& scope, ast::stmt_id id, ast::for_stmt const& loop)
{
    auto const file = scope.file;
    auto const& ast = ast_of(file);
    auto const int_type = type_of_builtin(builtins::k_int, file, span_of(file, id));

    // CHK-555: a query's candidates are the one thing besides an int range a `for` runs over
    if (is_candidates(file, loop.iterable))
        return check_candidate_loop(scope, id, loop);
    auto const walk = ast::is_valid(loop.iterable) ? range_walk_of(file, loop.iterable) : range_walk();
    auto const* const r = walk.range;
    // CHK-415: a step is an int constant of at least 1, so the walk's length is known from its bounds alone
    for (auto const step : walk.steps)
    {
        if (!ast::is_valid(step))
            continue;
        auto const value = constant_count(file, step, &scope);
        if (value.has_value() && value.value() >= 1)
            set_type(file, step, int_type);
        else
        {
            (void)check_expr(scope, step);
            report(diagnostic_kind::invalid_constant_argument, file, span_of(file, step),
                   "a range's step is an int constant of at least 1: a literal or a `const`");
        }
    }
    if (r == nullptr)
    {
        if (check_expr(scope, loop.iterable) != error_type)
            unsupported(file, span_of(file, loop.iterable), "a for over anything but an int range");
    }
    else
    {
        auto const bound = [&](ast::expr_id value)
        {
            auto const type = check_expr(scope, value);
            if (type != error_type && int_type != error_type && type != int_type)
                report(diagnostic_kind::type_mismatch, file, span_of(file, value),
                       cc::format("a for runs over int, got {}", out.name_of(type)));
        };
        bound(r->first);
        bound(r->last);
        // `..<` and `..=` are the two ranges (OP-8); anything else the AST reports
        if (sgl::is_valid(r->op) && text_of(file, file_of(file).at(r->op).where) != "..<"
            && text_of(file, file_of(file).at(r->op).where) != "..=")
            unsupported(file, span_of(file, loop.iterable), "a for over a range that is neither `..<` nor `..=`");
    }

    if (ast::is_valid(loop.type))
    {
        auto const declared = resolve_type(file, loop.type, &scope);
        if (declared != error_type && int_type != error_type && declared != int_type)
            report(diagnostic_kind::type_mismatch, file, span_of(file, loop.type),
                   cc::format("a for runs over int, got {}", out.name_of(declared)));
    }

    auto const visible = scope.locals.size();
    ++scope.depth;
    auto const* const n = ast::is_valid(loop.variable) ? ast.at(loop.variable).node.try_as<ast::name>() : nullptr;
    if (n != nullptr)
    {
        auto const self = target{.kind = target_kind::local, .index = i32(id)};
        set_type(file, loop.variable, int_type);
        set_target(file, loop.variable, self);
        judge_shadowing(file, text_of(file, n->where), n->where);
        declare_local(scope, {.name = text_of(file, n->where), .where = self, .type = int_type});
    }
    scope.loops.push_back({});
    (void)check_statements(scope, loop.body.statements);
    scope.loops.remove_back();
    --scope.depth;
    scope.locals.resize_down_to(visible);
}

type_id checker::check_loop(function_scope& scope,
                            ast::expr_id id,
                            ast::loop_expr const& loop,
                            bool yields_value,
                            bool& has_break)
{
    scope.loops.push_back({.yields_value = yields_value});
    (void)check_nested(scope, loop.body);
    auto const done = scope.loops.back();
    scope.loops.remove_back();

    has_break = done.has_break;
    if (!yields_value)
        return void_type;
    if (!done.has_break)
    {
        unsupported(scope.file, span_of(scope.file, id), "a loop without a break as a value");
        return error_type;
    }
    return is_valid(done.value) ? done.value : error_type;
}

void checker::check_break(function_scope& scope, source_span where, ast::expr_id value)
{
    auto const file = scope.file;
    // a `break` without a loop was reported by the AST pass
    if (scope.loops.empty())
    {
        (void)check_expr(scope, value);
        return;
    }
    // by index: checking the value may open a loop of its own, and the vector then moves
    auto const innermost = scope.loops.size() - 1;
    scope.loops[innermost].has_break = true;
    auto const yields_value = scope.loops[innermost].yields_value;

    if (!ast::is_valid(value))
    {
        if (yields_value)
            report(diagnostic_kind::type_mismatch, file, where, "this loop is a value, so its break carries one");
        return;
    }
    auto const type = check_expr(scope, value);
    if (!yields_value)
    {
        if (type != error_type)
            report(diagnostic_kind::type_mismatch, file, span_of(file, value),
                   "nothing reads the value of this loop, so its break carries none");
        return;
    }
    if (type == error_type)
    {
        scope.loops[innermost].value = is_valid(scope.loops[innermost].value) ? scope.loops[innermost].value : error_type;
        return;
    }
    auto const expected = scope.loops[innermost].value;
    if (!is_valid(expected) || expected == error_type)
        scope.loops[innermost].value = type;
    else if (type != expected)
        tell_apart(report(diagnostic_kind::type_mismatch, file, span_of(file, value),
                          cc::format("an earlier break of this loop carries {}, got {}", out.name_of(expected),
                                     out.name_of(type))),
                   expected, type);
}

void checker::check_return(function_scope& scope, source_span where, ast::expr_id value)
{
    auto const file = scope.file;
    auto const name = cc::string_view(out.at(scope.function).name);
    if (!ast::is_valid(value))
    {
        if (scope.result != error_type && scope.result != void_type)
            report(diagnostic_kind::type_mismatch, file, where,
                   cc::format("{} returns {}, and this return has no value", name, out.name_of(scope.result)));
        return;
    }
    if (scope.result == void_type)
    {
        auto const type = check_expr(scope, value);
        if (type != error_type && type != void_type)
            report(diagnostic_kind::type_mismatch, file, span_of(file, value),
                   cc::format("{} returns void, got {}", name, out.name_of(type)));
        return;
    }
    // CHK-82: the result type is expected of the value, which a literal converts to
    (void)check_expected(scope, value, scope.result);
    // CHK-541: `-> material.glass` returns values of those cases alone
    if (is_valid(scope.function) && out.at(scope.function).info >= 0)
        judge_cases(file, span_of(file, value), scope.result, cases_of(file, value, scope.result),
                    out.functions[out.at(scope.function).info].result_cases);
}

// ---- recursion ------------------------------------------------------------------------------------------------------

void checker::find_recursion(isize first, isize first_note, isize first_call)
{
    // 0 is unvisited, 1 is on the path, 2 is done; one entry per function of this layer, from note `first_note`
    // A lower layer's function is done: it calls only its own layer's, whose loops were found when it was checked.
    auto state = cc::vector<u8>::create_filled(notes.size() - first_note, 0);
    auto const state_of = [&](isize info) -> u8& { return state[info - first_note]; };
    auto const is_lower = [&](isize info) { return info < first_note; };
    auto path = cc::vector<symbol_id>();

    // Each function's calls, so a visit walks its own edges rather than every edge of the module.
    auto calls_of = cc::vector<cc::vector<isize>>::create_defaulted(notes.size() - first_note);
    for (auto i = first_call; i < calls.size(); ++i)
        if (auto const info = out.at(calls[i].caller).info; info >= 0 && !is_lower(info))
            calls_of[info - first_note].push_back(i);

    auto const visit = [&](auto&& self, symbol_id f) -> void
    {
        state_of(out.at(f).info) = 1;
        path.push_back(f);
        for (auto const i : calls_of[out.at(f).info - first_note])
        {
            // by value: a report does not touch `calls`, and a copy keeps this loop honest if one ever does
            auto const edge = calls[i];
            auto const callee = out.at(edge.callee).info;
            auto const seen = is_lower(callee) ? u8(2) : state_of(callee);
            if (seen == 0)
                self(self, edge.callee);
            if (seen != 1)
                continue;

            // The loop starts where the callee entered the path and closes on it again.
            auto loop = cc::string();
            auto is_inside = false;
            for (auto const s : path)
            {
                is_inside = is_inside || s == edge.callee;
                if (!is_inside)
                    continue;
                loop.appendf("{} -> ", out.at(s).name);
                notes[out.at(s).info].is_recursive = true;
            }
            loop += out.at(edge.callee).name;
            report(diagnostic_kind::recursive_call, edge.file, edge.where, cc::move(loop));
        }
        path.remove_back();
        state_of(out.at(f).info) = 2;
    };

    for (auto i = first; i < out.symbols.size(); ++i)
    {
        auto const& s = out.symbols[i];
        if (s.kind == symbol_kind::function && s.info >= 0 && !is_lower(s.info) && state_of(s.info) == 0)
            visit(visit, symbol_id(i));
    }
}

bool checker::inlines_whole(symbol_id function)
{
    auto const info = out.at(function).info;
    if (info < 0)
        return false;
    if (notes[info].inlines_whole != 0)
        return notes[info].inlines_whole == 1;

    auto result = out.at(function).state == symbol_state::checked && notes[info].is_body_sound
               && notes[info].are_defaults_sound && !notes[info].is_recursive;
    // Set before the callees are asked: a loop of calls is recursive, so nothing on it gets here twice.
    notes[info].inlines_whole = result ? 1 : 2;
    for (auto i = isize(0); result && i < calls.size(); ++i)
        if (calls[i].caller == function)
            result = inlines_whole(calls[i].callee);
    notes[info].inlines_whole = result ? 1 : 2;
    return result;
}
