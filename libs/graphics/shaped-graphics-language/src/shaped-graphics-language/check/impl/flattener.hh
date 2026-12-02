#pragma once

#include <clean-core/common/utility.hh>
#include <clean-core/container/set.hh>
#include <clean-core/memory/shared_ptr.hh>
#include <clean-core/sequence/sequence.hh>
#include <clean-core/string/format.hh>
#include <shaped-graphics-language/check/impl/checker.hh>
#include <shaped-graphics-language/check/resources.hh>
#include <shaped-graphics-language/interpret/interpret.hh>
#include <shaped-graphics-language/legalize/impl/walk.hh>

// The flattener of check/flatten.cc, which flatten_expr.cc, flatten_call.cc and flatten_stmt.cc define the rest of.

namespace sgl::check::impl
{
/// True where evaluating `id` writes what outlives it: a builtin call that is not pure.
bool writes_outside(flat_entry_point const& e, flat_expr_id id, int depth);
/// True where running `body` writes what outlives it: a print, a store to a buffer element, or an impure builtin.
bool writes_outside(flat_entry_point const& e, ast::range_of<flat_stmt_id> body, int depth);

/// A call reached from an entry point of a stage its callee's `@stages` leaves out (CHK-193).
struct stage_violation
{
    i32 file = 0;
    ast::expr_id call = ast::expr_id::none;
    symbol_id callee = symbol_id::none;
    /// The call written in the tree's own body that reaches it, the call itself where it stands there.
    call_site written = {};
    /// `any_hit` or `intersection` for a write through a binding in a traversal's decision (CHK-404); `none` otherwise.
    stage decision = stage::none;
    /// The decision is one an inline trace calls, rather than the entry point itself.
    bool is_inlined_decision = false;
    /// The decision is a candidate loop's body (CHK-556).
    bool is_candidate_body = false;
    /// The write is an assignment to a buffer's element, `call` its place; `callee` is then none.
    bool is_buffer_store = false;
    /// The write is an assignment to a member of a `@workgroup` binding, or a part of one, `call` its place; `callee` is
    /// then none.
    bool is_workgroup_store = false;
    /// The callee is a builtin only a test calls (CHK-512).
    bool is_test_only = false;
};

/// Reads the checked ASTs through the side tables and writes the STRUCTURED form of one entry point's flat tree.
///
/// A call of a function of the program is inlined where it stands: a block named after the callee, whose `return`s are
/// leaves of that block.
/// Nothing here hoists and nothing reorders; evaluation order is the legalizer's job alone.
/// Every body is known to be sound, so an unexpected shape is a gap of this pass: it sets `is_failed`, and the entry
/// point is dropped with an `unsupported-yet` at its name (CHK-213), which keeps a half-built tree away from every
/// emitter.
/// A value of the error type is not a gap: whatever gave it that type reported already.
struct flattener
{
    checker const& c;
    cc::vector<stage_violation> stage_violations;
    /// The decision an inline trace's loop is calling while its body is inlined: `any_hit` or `intersection` (CHK-404).
    stage inlined_decision = stage::none;
    /// The decision being inlined is a candidate loop's body rather than a trace's decision (CHK-556).
    bool is_candidate_body = false;
    /// The program's call of the trace whose decision is being inlined, which a note names (CHK-284).
    call_site decision_site = {};
    /// A barrier, a derivative, a subgroup or a quad operation a trace's decision reaches, which stands in non-uniform
    /// control flow whatever the ray (CHK-284); `written` is the trace's call.
    cc::vector<stage_violation> decision_group_calls;
    /// A test's calls of a builtin only the ray-tracing stages reach, which a test cannot run yet.
    cc::vector<stage_violation> ray_stage_calls;
    /// A compute entry point's calls of a quad operation, whose workgroup then forms its quads along one axis (CHK-380).
    cc::vector<stage_violation> quad_calls;
    /// A compute entry point's calls of a barrier or a subgroup operation, which read its group: a bare `@compute`
    /// reaches none (CHK-520), and one that reaches one has a size no warning judges (CHK-521).
    cc::vector<stage_violation> group_calls;
    /// The condition of every `assert` whose run would write what outlives it, which its caller reports (CHK-227).
    cc::vector<origin> effectful_asserts;
    /// Every `discard` the tree reaches, which only a pixel entry point may (CHK-277).
    cc::vector<origin> discards;
    /// An unrolled `for` the tree did not unroll, which its caller reports once (CHK-389).
    /// One whose bound is no constant is an error, and one that would write too many copies is a loop instead, and a warning.
    /// A `const if` whose condition is no constant is reported here too, as an error (CHK-425).
    struct unroll_report
    {
        diagnostic_kind kind = diagnostic_kind::invalid_constant_argument;
        i32 file = 0;
        source_span where;
        cc::string detail;
        /// The call the loop's function was inlined through, the innermost one; none for a loop of the tree's own body.
        call_site site = {};
    };
    cc::vector<unroll_report> unroll_reports;
    /// The features the `has` conditions of the branches being flattened grant (CHK-426).
    feature_set granted;
    /// The tree is a const's value, which reads no compile's target (CHK-426).
    bool is_const_evaluation = false;
    /// Why a const's value read what a compile stands for; empty where it read nothing of it.
    cc::string target_in_const;
    /// How many times the statement being written is written: the product of the copies of every unrolled `for` around it.
    /// It is what bounds a nest of them as a whole (CHK-389).
    i64 unrolled_copies = 1;
    /// How many copies of unrolled `for`s the statement being written stands in.
    i32 unrolled_depth = 0;
    /// The innermost unrolled `for` around the statement being written that is written as a loop, by its range.
    /// Inside it, an inner unrolled `for` whose bound reads its index has no constant bound, and is a loop too (CHK-389).
    struct looped_unroll
    {
        i32 file = 0;
        source_span where;
    };
    cc::optional<looped_unroll> looped_around;
    /// A walk of a range (CHK-415): the next `for` runs `k` over its own range, and its variable is `start + k * step`.
    /// Taken by the `for` it was set for before anything in its body is flattened.
    /// `start` is an `int`, or a `uint` holding its bits, and `step` is a value or the bits of one modulo 2^32: the
    /// variable is computed in `uint` wherever `int` arithmetic could overflow on the way to it (EVAL-6).
    struct walk_mapping
    {
        flat_expr_id start = flat_expr_id::none;
        i64 step = 1;
    };
    cc::optional<walk_mapping> pending_walk;
    /// A `for` stated to run at most n times over bounds that are no constants (CHK-528): `k` runs over `0 ..< n`,
    /// and each body starts by leaving once the range is done, the variable being `first + k`.
    /// `first` is none where the range starts at zero; taken like `pending_walk`.
    struct range_guard
    {
        local_id first = local_id::none;
        local_id end = local_id::none;
        bool is_inclusive = false;
    };
    cc::optional<range_guard> pending_guard;
    /// The `..=` range the next `for` counts the values of, a walk's or a bounded loop's: `flat_for::range_first` and
    /// `range_last`, each a literal or a read of an immutable local; taken like `pending_walk`.
    struct counted_range
    {
        flat_expr_id first = flat_expr_id::none;
        flat_expr_id last = flat_expr_id::none;
    };
    cc::optional<counted_range> pending_range;
    /// A pixel entry point's minted `@pixel struct`, which each of its own returns builds of the one color it gives
    /// (CHK-418); none for every other tree.
    type_id pixel_targets = type_id::none;
    /// A call of a builtin that needs a feature of the device, which the entry point then needs too (CHK-322).
    /// A value of a type that needs one, such as a `half`, counts alike (CHK-382).
    struct feature_use
    {
        i32 file = 0;
        ast::expr_id call = ast::expr_id::none;
        feature_set features;
        /// The functions whose bodies the call stands in, the tree's own first, each of which uses what it needs.
        cc::vector<symbol_id> within;
        /// A value rather than a call, which the note says.
        bool is_value = false;
        /// An assignment rather than a call, which the note says.
        bool is_store = false;
        /// What the `has` of the branches around the use granted, which then needs no `require` (CHK-426).
        feature_set granted;
    };
    cc::vector<feature_use> feature_uses;

    /// CHK-382: a value of `type` at `from` needs what the type needs, once per function it stands in.
    void note_value_use(type_id type, ast::expr_id from);
    /// CHK-345: an intersection entry point fused with the any hit of one record, which its own `return` runs.
    struct fusion
    {
        symbol_id any_hit = symbol_id::none;
        local_id payload = local_id::none;
        local_id box = local_id::none;
        local_id ends_search = local_id::none;
    };
    cc::optional<fusion> fused;

    /// Notes a call of `callee` whose `@stages` leaves out the stage of the entry point being flattened.
    /// A test has no stage, so it may reach what any stage may, but a builtin only the ray-tracing stages run.
    void judge_stage(ast::expr_id call, symbol_id callee);
    /// What a traversal decides how often to run, which then writes no memory through a binding (CHK-404): an
    /// `@any_hit` or `@intersection` entry point, or the decision an inline trace's loop is calling.
    [[nodiscard]] stage decision_stage() const;

    /// CHK-404: an assignment to a buffer's element, or to a part of one, from a decision.
    /// CHK-531: and one from a vertex, geometry or tessellation stage, which needs `vertex_pipeline_stores`.
    void judge_decision_store(flat_expr_id place, ast::expr_id target);
    /// CHK-531: records that a vertex, geometry or tessellation stage writes through a binding at `at`.
    void note_vertex_pipeline_store(ast::expr_id at, bool is_assignment);

    flat_entry_point entry;
    /// The tree is a test, whose own lines of type bool are checks (CHK-225); a function it calls has none.
    bool is_test = false;
    /// The index of every `for` of the test's own body around the statement being written, outermost first.
    cc::vector<local_id> test_loops;
    bool is_failed = false;
    /// The tree met the error type somewhere, so a failure has a diagnostic already (CHK-7).
    bool meets_error = false;

    /// True where the error type stands in `type` at any depth.
    [[nodiscard]] bool holds_error(type_id type) const;

    /// What a name of the source stands for, keyed the way `target_of` names it.
    struct bound_name
    {
        target where;
        local_id local = local_id::none;
        /// A parameter whose argument is a literal: the literal stands wherever the parameter is read.
        flat_expr_id literal = flat_expr_id::none;
        /// The parameter a read names for a debugger (EMIT-267); none for a binding of no such parameter.
        local_id described = local_id::none;
        /// A parameter of function type: a position in `closures`, the function a call of the parameter inlines.
        i32 closure = -1;
    };

    /// A function handed to a parameter of function type (CHK-318): a function of the program, or a lambda with the
    /// names it sees where it was written.
    struct closure
    {
        symbol_id function = symbol_id::none;
        i32 file = 0;
        ast::expr_id lambda = ast::expr_id::none;
        cc::vector<bound_name> bound;
        ast::range_of<call_site> chain;
        /// The function the lambda was written in.
        symbol_id owner = symbol_id::none;
        /// What the type parameters it sees stood for where it was written.
        cc::vector<type_id> bindings;
        /// The instance whose body it was written in, whose tables hold its types; -1 outside one (CHK-338).
        i32 instance = -1;
        /// The body of a candidate loop, a position in `candidate_loops`, which the prelude's loop hands each
        /// candidate to (EMIT-276, EMIT-277); -1 for a function or a lambda.
        i32 candidate_loop = -1;
    };
    cc::vector<closure> closures;
    /// Parallel to what `flatten_written` returned last: the closure a function argument hands over, -1 elsewhere.
    cc::vector<i32> written_closures;

    /// A loop of the source around the statement being written.
    struct loop_target
    {
        /// What a `continue` names, and a `break` without a value.
        label_id loop = label_id::none;
        /// The block around a `loop:` that is a value, which a `break value` leaves.
        label_id value_block = label_id::none;
        /// The copy of an unrolled `for`'s body being written, which a `continue` leaves rather than naming `loop`.
        label_id continue_block = label_id::none;
    };

    /// One function being written: the entry point at the bottom, then every call being inlined.
    /// CHK-435: the entry point keeps the strictest `@float` of every function whose body it inlines.
    void raise_float_level(symbol_id function)
    {
        if (!is_valid(function) || index_of(function) >= c.out.symbols.size())
            return;
        auto const& s = c.out.at(function);
        if (s.info < 0 || s.info >= c.out.functions.size())
            return;
        auto const level = c.out.functions[s.info].float_guarantee;
        if (u8(level) > u8(entry.float_guarantee))
        {
            entry.float_guarantee = level;
            entry.float_raised_by = function;
        }
    }

    struct frame
    {
        symbol_id function = symbol_id::none;
        i32 file = 0;
        type_id result = type_id::none;
        /// The block a `return` leaves; `none` for the entry point, whose `return` is the flat tree's.
        label_id return_label = label_id::none;
        /// The call sites every node of this frame was inlined through.
        ast::range_of<call_site> chain;
        cc::vector<bound_name> bound;
        cc::vector<loop_target> loops;
        /// The value blocks of the `case` arms being written, innermost last; a `yield` leaves the last.
        cc::vector<label_id> value_blocks;
        /// What the type parameters of a generic function stand for in this inlining, two by two (CHK-340).
        cc::vector<type_id> bindings;
        /// The instance of the generic function being written, whose tables its body reads; -1 for none (CHK-338).
        i32 instance = -1;
        /// A copy of the tree's own frame, which a candidate loop's body is written in: its `return` is the tree's.
        bool stands_for_root = false;
        /// A candidate loop's body, written inside the prelude's loop: the frames below it are no calls of its own, so
        /// a query of the body inlines that loop again without recursing.
        bool is_candidate_body = false;
    };
    cc::vector<frame> frames;

    /// The innermost frame is the tree's own body, or a candidate loop's body written in its stead.
    [[nodiscard]] bool is_root_frame() const { return frames.size() == 1 || frames.back().stands_for_root; }

    /// The innermost frame, as a handle rather than a reference.
    ///
    /// Inlining a call pushes a frame, which can move the stack, so a reference into it goes stale the moment
    /// anything is flattened through it — and a stale read here decides whether a `return` leaves the callee's
    /// block or the entry point, which is a miscompilation and not a crash.
    /// Outside a release build this checks that the stack has not moved since the handle was made.
    struct frame_ref
    {
        cc::vector<frame>* owner = nullptr;
#if CC_ASSERT_ENABLED
        frame const* base = nullptr;
#endif
        isize at = 0;

        [[nodiscard]] frame* operator->() const
        {
#if CC_ASSERT_ENABLED
            CC_ASSERT(owner->data() == base, "a frame handle outlived a push: inlining a call moves the stack, so read "
                                             "what you need first");
#endif
            return owner->data() + at;
        }
        [[nodiscard]] frame& operator*() const { return *operator->(); }
    };

    [[nodiscard]] frame_ref current();

    /// The statements of the list being written.
    cc::vector<flat_stmt_id> block;

    /// Read inside ONE expression, which no push can come between; everything else goes through `current`.
    [[nodiscard]] i32 file() const { return frames.back().file; }
    [[nodiscard]] ast::file_ast const& ast() const { return c.ast_of(file()); }
    [[nodiscard]] table_view tables() const
    {
        return {.module = &c.out, .file = file(), .instance = frames.back().instance};
    }

    flat_expr_id fail();

    /// The expression or statement being flattened, innermost, which a failure is located at (CHK-213).
    origin cursor;
    /// Where the first failure stood: what a report names, however deep the construct is.
    cc::optional<origin> first_failure;

    void mark_failed();

    /// Moves `cursor` to `at` until it goes out of scope.
    struct cursor_scope
    {
        flattener& f;
        origin outer;
        cursor_scope(flattener& f, origin at) : f(f), outer(f.cursor) { f.cursor = at; }
        ~cursor_scope() { f.cursor = outer; }
        cursor_scope(cursor_scope const&) = delete;
        cursor_scope& operator=(cursor_scope const&) = delete;
    };

    /// `type` as the current frame's bindings make it: a generic body names its type parameters, and the tree never does.
    [[nodiscard]] type_id concrete(type_id type);

    /// `written` is the name of the declaration the local stands for, empty for one this pass introduces (EMIT-267).
    local_id add_local(local_kind kind, cc::string_view desired, type_id type, cc::string_view written = {});
    /// EMIT-267: a parameter `written` that an inlined call bound to no let of its own, or an unrolled loop's counter,
    /// which only a debugger lists.
    /// It takes no name of the mint, since no target ever writes it.
    local_id add_described_local(cc::string_view written, type_id type, local_id names_local = local_id::none);
    /// `bound` for a parameter `p` of `type` whose argument stands wherever the body reads it, `value` an immutable local's
    /// read or a literal; the binding names the parameter for a debugger (EMIT-267).
    [[nodiscard]] bound_name bound_as_written(target where, cc::string_view written, type_id type, flat_expr_id value);

    /// The names of `entry.labels`, which are unique among the labels alone.
    name_mint label_names;

    label_id add_label(cc::string_view desired);

    template <class Node>
    flat_expr_id add_expr(type_id type, ast::expr_id from, Node node)
    {
        // A field or a swizzle of a swizzle reads the operand below it, so a place stays one assignable target.
        // That is what a `mut` parameter bound to a swizzle meets, wherever its body names a field of it (CHK-352).
        if constexpr (std::is_same_v<Node, flat_member>)
            if (is_valid(node.object))
                if (auto const* const inner = entry.at(node.object).node.template try_as<flat_member>();
                    inner != nullptr && inner->is_swizzle())
                {
                    auto const outer
                        = node.is_swizzle() ? node.letters : swizzle{.fields = {i8(node.member)}, .count = 1};
                    auto const composed = outer.over(inner->letters);
                    node = composed.count == 1 ? flat_member{.object = inner->object, .member = composed.fields[0]}
                                               : flat_member{.object = inner->object, .letters = composed};
                }
        type = concrete(type);
        note_value_use(type, from);
        // A builtin with an effect may give nothing, `store`, and its call is only ever an `eval`'s value.
        auto const is_effect_call = std::is_same_v<Node, flat_call> && type == checked_module::void_type;
        is_failed = is_failed || (!c.is_sound(type) && !is_effect_call);
        entry.exprs.push_back({.type = type,
                               .from = {.file = file(), .expr = from},
                               .inlined_through = current()->chain,
                               .node = cc::move(node)});
        return flat_expr_id(entry.exprs.size() - 1);
    }

    template <class Node>
    flat_stmt_id make_stmt(origin from, Node node)
    {
        entry.stmts.push_back({.from = from, .inlined_through = current()->chain, .node = cc::move(node)});
        return flat_stmt_id(entry.stmts.size() - 1);
    }

    template <class Node>
    void add_stmt(origin from, Node node)
    {
        block.push_back(make_stmt(from, cc::move(node)));
    }

    ast::range_of<flat_expr_id> add_list(cc::span<flat_expr_id const> list);

    ast::range_of<flat_stmt_id> add_list(cc::span<flat_stmt_id const> list);

    /// The constant arrays this tree reads, each bound once to a local of its own (EMIT-165).
    struct hoisted_constant
    {
        symbol_id symbol = symbol_id::none;
        local_id local = local_id::none;
    };
    cc::vector<hoisted_constant> hoisted_constants;
    /// Their `let`s, which stand in front of everything else of the tree's body.
    cc::vector<flat_stmt_id> hoisted_lets;

    /// The tree's own body: the hoisted constants' `let`s, then what was written.
    ast::range_of<flat_stmt_id> root_body();

    ast::range_of<flat_arm> add_arms(cc::span<flat_arm const> list);

    flat_expr_id local_ref(local_id local, ast::expr_id from);

    /// True for what may stand in several places and be evaluated in any of them: a literal, or an immutable local.
    [[nodiscard]] bool is_substitutable(flat_expr_id id) const;
    /// True where evaluating `id` reads nothing a body could write, so it gives one value wherever it is evaluated:
    /// literals, immutable locals and pure operations over them.
    [[nodiscard]] bool is_stable(flat_expr_id id, int depth = 0) const;
    /// EMIT-180: the let of `local` in the block being written, if the block reads it once outside a loop and its value
    /// is stable, folded into that one read.
    void substitute_single_use(local_id local);
    /// Conservatively true where statement `id` of a block expression may read `local`.
    [[nodiscard]] bool reads_in(flat_stmt_id id, local_id local) const;

    /// What `nonuniform i` or `uniform i` marks, `i`; none for anything else.
    [[nodiscard]] flat_expr_id marked_index(flat_expr_id id) const;

    /// An index that may stand in several places: a substitutable one, or a mark of one, the mark kept on it.
    [[nodiscard]] bool is_substitutable_index(flat_expr_id id) const;

    /// A construction of literals alone, such as a texel offset, which a target may take only as it is written.
    [[nodiscard]] bool is_literal_construction(flat_expr_id id) const;

    /// One more node that means what the substitutable `id`, or a construction of literals, means, attributed to `from`.
    flat_expr_id again(flat_expr_id id, ast::expr_id from);

    /// `index` as it may stand in several places: itself where it is substitutable, and otherwise a local of `kind`
    /// bound at `from`.
    /// A marked `i` binds `i` and marks the bound local, since a mark is read only where it indexes (CHK-300).
    flat_expr_id bound_index(flat_expr_id index, local_kind kind, cc::string_view name, origin from);

    /// `again` for an index, which keeps the place it was written: a diagnostic about the index of an element a
    /// parameter stands for belongs to the caller that wrote it, not to wherever the callee names the parameter.
    flat_expr_id again_as_written(flat_expr_id index, ast::expr_id from);

    /// `place` with every index it holds evaluated now, into a local where it is no substitutable value, so the place
    /// can stand wherever a `mut` parameter is named and mean the same element each time (CHK-316).
    flat_expr_id pin_place(flat_expr_id place);

    /// True for a texture, an image, a sampler or a buffer read from its binding, and a file-scope sampler: it is no
    /// value a local could hold, and it stands wherever it is named, since naming one has no effect.
    [[nodiscard]] bool is_resource_member(flat_expr_id id) const;

    /// What stands wherever a name for the resource `value` is read: the member itself, or the element of a binding
    /// array at its index evaluated once, here (CHK-366, CHK-536).
    /// None where `value` is neither, which no target could hold in a local.
    flat_expr_id resource_stand_in(flat_expr_id value);

    /// A value that is read more than once and evaluated once, where it stands.
    /// `first` is what stands in place of the value, and every later read is `again(later, …)`.
    struct evaluated_once
    {
        flat_expr_id first = flat_expr_id::none;
        flat_expr_id later = flat_expr_id::none;
    };

    /// A substitutable value stays as it is.
    /// Any other becomes `block $name { let name = value; leave $name name }`, and the later reads name that local:
    /// the block stands where the value stood, so nothing is evaluated earlier or later than the source says.
    evaluated_once evaluate_once(flat_expr_id value, cc::string_view name, ast::expr_id from);

    // ---- swizzles ---------------------------------------------------------------------------------------------------

    /// The fields of `operand` a swizzle reads.
    struct swizzled
    {
        ast::expr_id operand = ast::expr_id::none;
        swizzle letters;
    };

    /// True for the member `id` that is a swizzle, or a field of one.
    [[nodiscard]] bool is_swizzled(ast::expr_id id) const;

    /// What the `is_swizzled` member `id` reads, through every swizzle below it: `v.zyx.yx` reads `v.yz`, and `v.zy.x`
    /// reads `v.z`.
    [[nodiscard]] swizzled swizzled_at(ast::expr_id id) const;

    /// The type of field `field` of a value of `type`.
    [[nodiscard]] type_id field_type(type_id type, i32 field) const;

    /// One field of `object`, or the swizzle `letters` of it, which is `type`.
    /// A prelude vector's swizzle is a member of its own; a struct of the program's is the construction of the vector it
    /// means, from an operand that is no local evaluated once (EMIT-142).
    flat_expr_id swizzle_of(flat_expr_id object, swizzle letters, type_id type, ast::expr_id id);

    /// CHK-391: `value as texel[F]` of the texel type `type` and of another width: its leading components, or
    /// all of them and the rest of (0, 0, 0, 1), from an operand that is evaluated once.
    flat_expr_id texel_conversion(flat_expr_id value, type_id type, ast::expr_id id);

    flat_expr_id read_swizzle(swizzled const& s, type_id type, ast::expr_id id);

    /// `v.zy = value`, and `v.zy op= value`, whose operand's indices are evaluated once, before the value (CHK-352).
    void flatten_swizzle_assign(origin from, ast::assign_stmt const& assign, cc::string_view op);

    // ---- expressions ------------------------------------------------------------------------------------------------

    flat_expr_id flatten_expr(ast::expr_id id);

    /// A case of `type`; a case of a builtin enum is a literal of what the targets write it as: a bool, or an int.
    flat_expr_id enum_value(type_id type, ast::expr_id from, i32 case_index);

    /// A const stands for its value, written where the name stood.
    flat_expr_id constant_value(type_id type, ast::expr_id from, constant_info const& info);

    /// The scalars of a computed const from `at` on, built back into a value of `type` in the shape every target
    /// constructs one: a vector of its scalars, a matrix of its columns, a struct of its members and an array of its
    /// elements.
    flat_expr_id value_of(type_id type, ast::expr_id from, cc::span<scalar const> leaves, isize& at);

    /// The scalars of a value of `t` that is `v` in every float and zero, the first case, or false everywhere else;
    /// false for a type that holds a resource.
    bool leaves_of(type_id t, f32 v, cc::vector<scalar>& out) const;

    /// A number literal as the type it was checked as, which a conversion may have made other than its default.
    flat_expr_id flatten_number(ast::expr_id id, type_id type);

    /// What an operator over number literals folded to, as the type it was checked as.
    flat_expr_id flatten_folded(ast::expr_id id, type_id type, number_literal const& n);
    /// `lhs == rhs` of two arrays, or `!=` where not `is_equal`: a loop over the elements, each side evaluated once.
    flat_expr_id flatten_array_equality(ast::expr_id id, type_id type, bool is_equal, flat_expr_id lhs, flat_expr_id rhs);

    /// `[a, b, c]` of an array type, its elements in the order written (EVAL-91).
    flat_expr_id flatten_array_literal(ast::expr_id id, type_id type, ast::array const& literal);

    /// CHK-289: `T[N].filled(v)` is a local every element of which is assigned `v`, evaluated once.
    /// A nested array filled with its innermost element assigns `v` to every scalar, one loop per level.
    flat_expr_id flatten_filled(ast::expr_id id, type_id type, ast::call const& call);

    flat_expr_id flatten_call(ast::expr_id id, type_id type, target const& where, ast::call const& call);

    /// CHK-329: `trace(world, r, set.ray, mut p)` is the target's trace, with the ray's position in its set as its
    /// contribution and its miss, and the set's size as its multiplier.
    /// The payload is handed over as a local the call writes through, copied in and out where it is another place.
    flat_expr_id flatten_ray_trace(ast::expr_id id, ast::call const& call, ray_trace const& t);
    /// `h.invoke(mut p)`: the hit object's shaders, run on the payload (CHK-434).
    flat_expr_id flatten_hit_invoke(ast::expr_id id, ast::call const& call);

    /// CHK-345: a report beyond the ray's range is none, and one in it is what the any hit decides of it.
    flat_expr_id decide_report(origin from, flat_expr_id reported);

    /// CHK-344: `table[i](mut p)` is a call of callable `base + i` of the program's callable section, where `base` is
    /// the table's place in it (CHK-562).
    flat_expr_id flatten_callable_call(ast::expr_id id, ast::call const& call, callable_call const& t);

    /// The element `place` names, over a local holding its index where evaluating the index twice could differ.
    flat_expr_id with_bound_index(flat_expr_id place, ast::expr_id id);

    /// True where a call of a program function is inlined rather than written as a call of the target.
    [[nodiscard]] bool is_inlined(symbol_id callee) const;

    /// A call as its record says: the written arguments evaluated in the order written, each filling its parameter.
    flat_expr_id flatten_bound_call(ast::expr_id id, type_id type, call_record const& record);

    /// The subscript `img[xy]` of an `@atomic` image a call updates as its first argument; none for any other call.
    [[nodiscard]] ast::expr_id atomic_texel_of(call_record const& record) const;

    /// CHK-373: `img[xy].max(v)` is the texel's own atomic, which takes the image, its coordinates and the operands.
    /// The coordinates are those of the plain image's `load`, which the check pass resolved at the subscript.
    flat_expr_id flatten_texel_atomic(ast::expr_id id, type_id type, call_record const& record, ast::expr_id texel);

    /// The prelude's internal atomic `name` of a texel of `image`, by the image's shape and texel.
    [[nodiscard]] symbol_id texel_atomic(cc::string_view name, check::type_info const& image) const;

    /// CHK-561: an integer atomic's reducible update at a `nonuniform` index into a binding array, written as the
    /// prelude's functions where the device's driver combines such an atomic across the elements.
    /// None, with nothing written, for every other call, or where the device's driver needs nothing: the caller then
    /// goes on with `values` as they are.
    flat_expr_id flatten_nonuniform_atomic(ast::expr_id id,
                                           type_id type,
                                           call_record const& record,
                                           cc::span<flat_expr_id const> values);

    /// The element of a binding array at a `nonuniform` index that the place `place` lies in; none for any other place.
    [[nodiscard]] flat_expr_id nonuniform_element_of(flat_expr_id place) const;

    /// The call of the expression statement being flattened, whose value nothing reads; none inside any other.
    ast::expr_id discarded_call = ast::expr_id::none;
    /// How many of CHK-561's rounds are being inlined, whose subgroup operations see the invocations that reach them
    /// (`flat_call::is_active_lanes`).
    i32 active_lanes_depth = 0;

    /// A builtin or a construction over `values`, written in the order the call wrote them.
    /// Where the parameters take them in that order and no two have an effect, they stand in the call itself.
    /// Otherwise each is bound by a `let` in the order written, since a target may evaluate a call's arguments in any
    /// order (EVAL-82), and the call reads the locals.
    flat_expr_id target_call(ast::expr_id id,
                             type_id type,
                             symbol_id callee,
                             cc::span<flat_expr_id const> values,
                             cc::span<i32 const> slots);

    /// True where evaluating `id` has an effect, an inlined call's body included.
    /// A block whose only leave is its last statement leaves its value where it stood (LEGAL-15).
    /// So an inlined `fun f() => counter.add(1)` is an impure call in the text, written wherever the target puts it.
    [[nodiscard]] bool calls_impure(flat_expr_id id, int depth) const;

    /// `a == b` over void: both sides run for their effects, in order, and the answer is known before either does.
    flat_expr_id flatten_void_equality(ast::expr_id id, type_id type, bool is_equal, ast::expr_id lhs, ast::expr_id rhs);

    flat_expr_id builtin_call(ast::expr_id id, symbol_id callee, cc::span<flat_expr_id const> arguments);

    /// A sampling call without its sampler calls the record that takes one, with the texture's `@sampler` after the
    /// coordinate (CHK-279): a member of its binding, or a file-scope sampler.
    /// The check pass has made sure the texture names one.
    flat_expr_id default_sampled_call(ast::expr_id id, builtin_id with_sampler, cc::span<flat_expr_id const> arguments);

    /// The values of a call's written arguments, in the order written.
    /// A splat stands for one member access per field, and its value is evaluated once: where the first one stands.
    cc::vector<flat_expr_id> flatten_written(cc::span<written_argument const> written);

    /// The closure the function argument `expr` hands over: a lambda, a function's name, or a parameter handed on.
    i32 closure_of(ast::expr_id expr);

    /// `f(args)` where `f` is a parameter of function type: the function it was handed, inlined here (CHK-319).
    flat_expr_id flatten_closure_call(ast::expr_id id, type_id type, i32 handed, call_record const& record);

    /// PROTOTYPE: `fwd_diff` or `bwd_diff` of core.sgl, whose derivative flatten_diff.cc writes in place of its body.
    [[nodiscard]] bool is_diff_call(symbol_id callee) const;
    /// PROTOTYPE: `no_diff` of core.sgl, a value a derivative holds constant.
    [[nodiscard]] bool is_detach_call(symbol_id callee) const;

    flat_expr_id flatten_diff(ast::expr_id id, type_id type, call_record const& record);

    /// Why the tree failed, where a pass knows better than CHK-213's words; empty otherwise.
    cc::string failure_detail;

    /// How many `fwd_diff` and `bwd_diff` are inlining the function they differentiate right now.
    i32 diff_depth = 0;

    /// The derivatives written by hand for a function: `@forward(f)` and `@backward(f)`.
    struct custom_derivatives
    {
        symbol_id forward = symbol_id::none;
        symbol_id backward = symbol_id::none;
    };
    [[nodiscard]] custom_derivatives custom_derivatives_of(symbol_id function) const;

    /// A call, inside a function being differentiated, of a function with a derivative written by hand.
    /// Its arguments are bound to `arguments`, one per parameter, and its block's label keys it in `custom_calls`.
    struct custom_call
    {
        symbol_id function = symbol_id::none;
        custom_derivatives derivatives;
        cc::vector<local_id> arguments;
        ast::expr_id call = ast::expr_id::none;
        /// `no_diff(x)`, whose derivative is zero: its argument is bound inside it, so nothing it reads is followed.
        bool is_detached = false;
    };
    cc::map<i32, custom_call> custom_calls;

    /// The call `id` of `record.callee`, which has a derivative written by hand, inlined over locals that hold its
    /// arguments; the derivative takes those locals rather than the body.
    flat_expr_id flatten_custom_call(ast::expr_id id,
                                     type_id type,
                                     call_record const& record,
                                     custom_derivatives d,
                                     cc::span<flat_expr_id const> values);

    /// What the tree is written for: the compile's target, and none for a test, which the interpreter runs (CHK-426).
    /// Reading it is a decision the tree takes for that target, which `reads_target` keeps.
    [[nodiscard]] compile_target compiled_for() const
    {
        reads_target = true;
        return is_test ? compile_target() : c.compiled_target;
    }
    /// Whether the tree decided anything by its target, which makes it that target's alone (EMIT-283).
    mutable bool reads_target = false;
    /// `target_api` and `target_language` of the prelude, which a compile stands for (CHK-426): the position of the case
    /// the compile names, or -1 for every other symbol.
    [[nodiscard]] i32 target_case_of(symbol_id constant) const;
    /// `has(f)` of the prelude, which the device this compile writes for answers (CHK-426).
    [[nodiscard]] bool is_has_call(symbol_id callee) const;
    /// A `has` call as the literal its device makes of it; its feature must be a constant once inlined.
    flat_expr_id flatten_has(ast::expr_id id, type_id type, call_record const& record);
    /// What a condition of the current file grants the branch it guards: the features of the `has` calls it is, or the
    /// `and` of, that this compile's device has (CHK-426).
    [[nodiscard]] feature_set grants_of(ast::expr_id condition);
    /// What `make()` flattens, with the features `condition` grants added to `granted` while it does (CHK-426).
    template <class F>
    auto granting(ast::expr_id condition, F&& make)
    {
        auto const outer = granted;
        granted |= grants_of(condition);
        auto result = make();
        granted = outer;
        return result;
    }
    /// EMIT-266: what a side a constant does not take consults, which is a variant of the entry all the same.
    /// `flatten_untaken` flattens that side on a copy of this flattener, which is dropped but for what it consulted, so
    /// nothing of it reaches the entry and nothing judges it (CHK-356).
    /// A side is probed once for each place it is inlined at, however often that place repeats, such as in an unrolled
    /// loop: `node` is the side's first node in the current file, which with the call chain names it.
    template <class F>
    void probe_consults(u32 node, F&& flatten_untaken)
    {
        auto key = cc::format("{}:{}", file(), node);
        for (auto const& site : entry.at(current()->chain))
            key.appendf("<{}:{}", site.file, ast::index_of(site.call));
        if (!probed.is_valid())
            probed = cc::make_shared<cc::set<cc::string>>();
        if (probed->contains(key))
            return;
        probed->insert(key);
        auto copy = *this;
        flatten_untaken(copy);
        entry.consulted |= copy.entry.consulted;
    }
    /// EMIT-266: whether some grant of this target's device makes `condition` `wanted`, so the side that value leads to
    /// is a variant: a condition no `has` decides, by the target, an option or a constant alone, is no axis of it.
    /// `first` is the first expression flattening it made, so its `has` literals are those of `has_literals` from it.
    [[nodiscard]] bool could_take(flat_expr_id condition, isize first, bool wanted);
    /// Every literal a `has` was flattened to, in order, which `could_take` sets each way.
    cc::vector<flat_expr_id> has_literals;
    /// The sides probed so far, shared by this flattener and the copies its probes make.
    cc::shared_ptr<cc::set<cc::string>> probed;
    /// EMIT-266: what the conditions of the preambles a body in target text `text` brings consult (CHK-529).
    void consult_preambles_of(i32 text);
    /// The case of a feature an argument names as a constant, `.subgroups`; -1 where it names none.
    [[nodiscard]] i32 feature_case_of(ast::expr_id argument);
    /// Refuses what a compile stands for inside a const, whose value one check computes for every compile (CHK-426).
    /// True where it refused, which makes the flattening fail.
    bool refuses_target_in_const(cc::string_view what);

    /// `by_target(native, emulated)` of raytracing.sgl: both lambdas written out, each a block, and one node holding both.
    [[nodiscard]] bool is_by_target(symbol_id callee) const;

    flat_expr_id flatten_by_target(ast::expr_id id, type_id type, call_record const& record);

    /// The closure `handed`, called with nothing, as a block that leaves with its value.
    flat_expr_id closure_block(ast::expr_id id, type_id type, i32 handed, cc::string_view name);

    /// The closure `handed`, inlined over `values`, which `slots` assigns to its parameters.
    flat_expr_id call_closure(ast::expr_id id,
                              type_id type,
                              i32 handed,
                              cc::span<flat_expr_id const> values,
                              cc::span<i32 const> slots,
                              cc::span<i32 const> argument_closures);

    /// `any_hit` for a candidate, `intersection` for a box: what a decision of that parameter is to the traversal.
    [[nodiscard]] stage decision_of(type_id type) const;

    /// `a < b <= c` is `a < b and b <= c` with `b` evaluated once, and the `and` keeps `c` unevaluated where it must.
    flat_expr_id flatten_chain(ast::expr_id id, type_id type, ast::comparison_chain const& chain);

    /// A `loop:` somebody reads the value of: a block around the loop, which a `break value` leaves.
    flat_expr_id flatten_value_loop(ast::expr_id id, type_id type, ast::loop_expr const& loop);

    /// The scrutinee, the arms and the default of a `case`; `value_block` is the block an arm's value leaves.
    flat_case flatten_case_parts(ast::case_expr const& node, label_id value_block);

    /// The `==` that compares the scrutinee with a pattern; an enum compares as the `int` its cases are.
    symbol_id equality_for(flat_expr_id scrutinee) const;

    /// The prelude's `bool`, even where the user file shadows the name.
    [[nodiscard]] type_id bool_type() const;

    // ---- checks -----------------------------------------------------------------------------------------------------

    /// A check of a test or an `assert`: every node of `condition` is materialized into a `var` of its own, in the order
    /// and under the conditions the plain expression would run them, and the report reads those `var`s (CHK-229).
    void flatten_check(origin from, ast::expr_id condition, bool stops, ast::expr_id message = ast::expr_id::none);
    /// CHK-424: the text of quoted literal `message` around its interpolations, added to `entry.messages`; its position.
    [[nodiscard]] i32 add_message(ast::expr_id message);
    /// Each interpolation of quoted literal `message`, flattened where it stands, in source order.
    [[nodiscard]] ast::range_of<flat_expr_id> flatten_message_values(ast::expr_id message);

    /// A `var` for node `node` of a check, declared without a value where the node's statements begin.
    local_id check_var(ast::expr_id id);

    void assign_check(local_id local, ast::expr_id from, flat_expr_id value);

    /// A node that is only a value.
    local_id check_leaf(ast::expr_id id, i32 parent, cc::vector<flat_check_node>& nodes);

    /// `callee` called with the values of two nodes, as the comparison the check pass resolved.
    flat_expr_id compare_call(ast::expr_id id, symbol_id callee, local_id lhs, local_id rhs);

    [[nodiscard]] static bool is_comparison(cc::string_view op);

    local_id materialize(ast::expr_id id, i32 parent, cc::vector<flat_check_node>& nodes);

    /// `a < b <= c`: each link is a comparison node, and link i + 1 and its new operand run only where link i held.
    local_id materialize_chain(ast::expr_id id,
                               ast::comparison_chain const& chain,
                               i32 parent,
                               cc::vector<flat_check_node>& nodes);

    /// The prelude's `int`, which an enum's comparison runs on, even where the user file shadows the name.
    type_id int_type() const;

    /// `a or b` is a list of patterns rather than the `or` of the language (CHK-157).
    void collect_patterns(ast::expr_id id, cc::vector<flat_expr_id>& into);

    /// The body of a `case` arm or of a branch of an `if` value; `value_block` is what its value leaves, or none.
    ast::range_of<flat_stmt_id> flatten_arm_body(ast::body const& result, label_id value_block);

    /// A `case` somebody reads the value of: a block around it, which every arm leaves.
    flat_expr_id flatten_value_case(ast::expr_id id, type_id type, ast::case_expr const& node);

    /// `if c => a else b` somebody reads the value of: a block around an `if` whose branches leave it (CHK-375).
    /// Only the branch the condition takes runs.
    /// A branch CHK-356 resolves is the taken side alone, and an arrow side that is a value is its expression.
    flat_expr_id flatten_value_if(ast::expr_id id, type_id type, ast::if_expr const& node);

    /// The value of the side of an `if` value that a constant takes: an arrow's expression, or a block it leaves.
    flat_expr_id taken_value(ast::expr_id id, type_id type, ast::body const& then);

    /// CHK-356: the value of `condition` where it is a constant, which a branch on it is replaced by the taken side of.
    /// Nothing for a condition that is no constant, and for one with no value, which `judge_constants` reports.
    [[nodiscard]] cc::optional<bool> constant_condition(flat_expr_id condition) const;

    /// The taken side of a branch on a constant, as a block of its own, so its locals stay in its scope.
    void add_taken(origin from, ast::range_of<flat_stmt_id> body);

    /// The branches of an `if` value, each an `if` nested in the `else` of the one before; the last has no condition.
    /// `first`, where valid, is the first condition flattened already.
    void flatten_if_branches(origin from,
                             cc::span<ast::if_branch const> branches,
                             label_id value_block,
                             flat_expr_id first = flat_expr_id::none);

    // ---- calls ------------------------------------------------------------------------------------------------------

    struct inlined_body
    {
        label_id label = label_id::none;
        ast::range_of<flat_stmt_id> body;
    };

    /// The call sites a node inlined through `call` stands under: the current frame's, then `call`.
    ast::range_of<call_site> chain_through(ast::expr_id call, symbol_id callee);

    /// Binds a value to parameter `p` in the current frame: a literal or an immutable local stands for it, and
    /// anything else is bound once by a `let` of the block being written.
    /// `keeps_constructions` binds a construction of literals as it stands, for a builtin that takes one only so.
    /// `inlined` binds a parameter of a function whose body is inlined here, which a debugger lists (EMIT-267); a
    /// builtin's default is no variable of the source's.
    void bind_parameter(parameter const& p, flat_expr_id value, bool keeps_constructions = false, bool inlined = true);

    /// The default of every parameter `slots` leaves unfilled, flattened in the callee's frame, which is the current
    /// one, and bound in parameter order (EVAL-80, EVAL-81).
    void bind_defaults(cc::span<parameter const> parameters, cc::span<i32 const> slots);

    /// `inline_bound` for arguments that fill the parameters in order, one each.
    inlined_body inline_call(ast::expr_id call, symbol_id callee, cc::span<flat_expr_id const> arguments);

    /// The body of `callee` as the statements of a block named after it.
    /// `values` were written in the caller's frame, in the order the call wrote them, and are bound at the top of the
    /// block in that order; `slots` says which parameter each one fills.
    inlined_body inline_bound(ast::expr_id call,
                              symbol_id callee,
                              cc::span<flat_expr_id const> values,
                              cc::span<i32 const> slots,
                              cc::span<i32 const> handed = {},
                              cc::span<type_id const> type_arguments = {});

    // ---- statements -------------------------------------------------------------------------------------------------

    ast::range_of<flat_stmt_id> flatten_body(ast::body const& body);

    void flatten_return(origin from, ast::expr_id value);

    /// The run of tagged strings `stmt` opens, as the call of its function that the emitter writes as the text of the
    /// language this compile writes; nothing for a statement that opens no run (CHK-427).
    void flatten_target_text(origin from, ast::stmt_id stmt);

    /// `is_const` for a `const if`, whose condition that no constant decides is an error (CHK-425).
    void flatten_if(origin from, cc::span<ast::if_branch const> branches, bool is_const = false);
    /// CHK-432: each text type the tree holds a value of, as this compile spells it, into `entry.text_types`.
    /// A field or a constructor of one that the compile spells in its target's text is reported.
    void judge_text_types();
    /// CHK-522: every struct with a target layout the tree holds as the struct of the branch this compile takes, its
    /// fields renumbered to that order; one no branch of holds on this compile is reported.
    void place_target_layouts();

    void flatten_assign(origin from, ast::assign_stmt const& assign);

    /// CHK-367: `img[xy] = v` is the `store` the check pass resolved, and `img[xy] op= v` loads the texel first.
    /// A compound one evaluates the image's index and the coordinates once, which the load and the store both read.
    void flatten_texel_store(origin from, ast::assign_stmt const& assign, texel_store const& t);

    /// What `place op= value` reads the place as, which is the place read a second time.
    /// A local or a member of one holds nothing to evaluate, so it is simply flattened again.
    /// A buffer element's index is evaluated once (EVAL-14): the place gets its first evaluation, and the read the local
    /// that holds it.
    flat_expr_id read_of_place(flat_expr_id place, ast::expr_id target);

    [[nodiscard]] bool has_array_index(flat_expr_id id) const;

    /// The place `id` read a second time, each array index in it evaluated once: the place keeps the first evaluation,
    /// and the read takes the local that holds it (EVAL-14).
    flat_expr_id reread(flat_expr_id id, ast::expr_id from);

    /// The most copies of its body an unrolled `for` writes, each counted once per copy of the unrolled loops around it (CHK-389).
    static constexpr i64 k_max_unrolled = 256;

    /// The value of constant `bound`, an int, where it is one; nothing for anything else.
    /// The innermost call the statement being written was inlined through, none in the tree's own body.
    [[nodiscard]] call_site innermost_call() const;

    [[nodiscard]] cc::optional<i32> constant_int(flat_expr_id bound) const;

    /// The label a run of `id` certainly leaves to, `none` for a return, where no run of it reaches its end.
    /// Nothing where a run may reach its end, or where two of them leave to different places.
    [[nodiscard]] cc::optional<label_id> certain_exit(flat_stmt_id id) const;

    [[nodiscard]] cc::optional<label_id> certain_exit(ast::range_of<flat_stmt_id> body) const;

    /// CHK-389: `@unroll for i in a ..< b`, as one block holding a block per index, each a copy of the body in which
    /// `i` is that index's literal.
    /// A `break` leaves the outer block and a `continue` the copy it stands in, which is what they do in the loop.
    /// A range whose copies would pass the limit is the loop it would be without the attribute, and a warning says so.
    /// With `is_inclusive` the range is `first ..= end`, which it only ever unrolls with no constant bound: refused, or
    /// inside a loop that fell back, the inclusive loop itself; `counts_values` is a walk's counting loop.
    void flatten_unrolled_for(origin from,
                              ast::stmt_id id,
                              ast::for_stmt const& loop,
                              flat_expr_id first,
                              flat_expr_id end,
                              bool is_inclusive = false,
                              bool counts_values = false);

    /// CHK-389's copies of the body for the `count` values from `low`, in a block, or `as_loop` where they would pass
    /// the limit; a walk pending for the loop maps each value.
    void unroll_copies(origin from,
                       ast::stmt_id id,
                       ast::for_stmt const& loop,
                       i32 low,
                       i64 count,
                       type_id type,
                       cc::function_ref<void()> as_loop);

    /// An unrolled `for` written as a loop by `as_loop`, which the unrolled `for`s inside it see.
    void flatten_fallen_back_for(ast::for_stmt const& loop, cc::function_ref<void()> as_loop);

    /// CHK-578: `@unroll(n) for i in a ..< b`, or `a ..= b` where `is_inclusive`: a loop running n copies of the body per
    /// trip, then one running a copy per value left, both in one block that a `break` leaves.
    /// With `@max_iterations(m)` both are `for` loops over constant bounds that leave once their trips are run (EVAL-147),
    /// and no step of either form overflows an int.
    /// `end` is an int, a walk's count among them (`first` its literal 0).
    /// With `counts_values` it is a walk's counting loop over `0 ..= end`, `end` read as a `uint` (EVAL-102), and the walk's
    /// range is pending as `pending_range`.
    /// Over `..=` nothing tests the range before the loops: it holds a value (EVAL-101), which the block around them
    /// carries for the interpreter and the robustness profiles alone (LEGAL-65).
    /// A range of constants whose loop runs no more than n values is CHK-389's copies, and a loop whose n + 1 copies
    /// would pass CHK-389's limit is `as_loop`, the loop it would be without the attribute, and a warning says so.
    void flatten_partial_for(origin from,
                             ast::stmt_id id,
                             ast::for_stmt const& loop,
                             flat_expr_id first,
                             flat_expr_id end,
                             bool is_inclusive,
                             i32 n,
                             cc::function_ref<void()> as_loop,
                             bool counts_values = false);

    /// `@unroll(false)` on the loop `id`, which stays a loop and asks its target to keep it one (CHK-414).
    [[nodiscard]] bool is_rolled(ast::stmt_id id) const;

    /// `@unroll` on the loop `id`, written without `false` (CHK-389), a count among them.
    [[nodiscard]] bool is_unrolled(ast::stmt_id id) const;

    /// The n of `@unroll(n)` on the loop `id` (CHK-578), none for any other form of the attribute and without one.
    [[nodiscard]] cc::optional<i32> unroll_count(ast::stmt_id id);

    /// `for i in a ..< b` as a loop of the flat tree, whose bounds `first` and `end` are flattened already.
    /// With `is_inclusive` it is `for i in a ..= b`, `end` being the last value: the flat tree's do-while (EVAL-101).
    /// With `counts_values` it is a walk's counting loop over `0 ..= end`, `end` read as a `uint`, whose index is a
    /// `uint` unless `end` is a constant an int holds, so no step past the largest int overflows (EVAL-102, EVAL-150).
    void flatten_looped_for(origin from,
                            ast::stmt_id id,
                            ast::for_stmt const& loop,
                            flat_expr_id first,
                            flat_expr_id end,
                            bool is_inclusive = false,
                            bool counts_values = false);

    /// The n of `@max_iterations(n)` on the loop `id` (CHK-528), none without one.
    [[nodiscard]] cc::optional<i32> max_iterations_of(ast::stmt_id id);

    /// `end` lowered to `first + n` where both are constants and the range holds more than the stated n.
    [[nodiscard]] flat_expr_id within_max_iterations(ast::stmt_id id,
                                                     flat_expr_id first,
                                                     flat_expr_id end,
                                                     ast::expr_id where);

    /// A `for` over bounds that are no constants, at most `bound` times: `k` over `0 ..< bound`, behind a guard.
    void flatten_bounded_for(origin from,
                             ast::stmt_id id,
                             ast::for_stmt const& loop,
                             flat_expr_id first,
                             flat_expr_id end,
                             bool is_inclusive,
                             i32 bound);

    /// Whether the guarded range has a value at `k`, computing no value past its end.
    [[nodiscard]] flat_expr_id range_continues(range_guard const& guard, local_id k, ast::expr_id where);

    /// `@max_iterations(n) while c`: `for k in 0 ..< n` whose body starts by leaving where `c` is false.
    void flatten_bounded_while(origin from, ast::while_stmt const& loop, i32 bound);

    /// `for i in a ..= b` (EVAL-101): the `for` over `a ..< b + 1` where both are constants and `b` is below the largest
    /// int, and otherwise the flat tree's inclusive `for`, a do-while that leaves after its value `b`.
    /// Constant bounds whose `a` is past `b` are `empty-inclusive-range` (CHK-579).
    void flatten_inclusive_for(origin from,
                               ast::stmt_id id,
                               ast::for_stmt const& loop,
                               flat_expr_id first,
                               flat_expr_id last);

    /// `for i in a ..= b` with no `@unroll(n)`, whose bounds are not both constants below the largest int: the
    /// unrolled copies of a constant range up to the largest int, the bounded loop of `@max_iterations`, or the flat
    /// tree's inclusive `for`.
    void flatten_inclusive_loop(origin from,
                                ast::stmt_id id,
                                ast::for_stmt const& loop,
                                flat_expr_id first,
                                flat_expr_id last);

    /// A range or a walk whose values pass what an unrolled `for` writes, warned and written as its loop (CHK-389).
    void fall_back_inclusive(origin from,
                             ast::stmt_id id,
                             ast::for_stmt const& loop,
                             flat_expr_id first,
                             flat_expr_id last,
                             bool counts_values,
                             cc::string_view what);

    /// A walk of `first ..= last` (EVAL-102), its bounds flattened and held already: the flat tree's inclusive `for` over
    /// the index of its last value, which carries the range for the checks (EVAL-101), or `@unroll(n)`'s loops over it.
    void flatten_inclusive_walk(origin from,
                                ast::stmt_id id,
                                ast::for_stmt const& loop,
                                checker::range_walk const& walk,
                                flat_expr_id first,
                                flat_expr_id last);

    /// The walk set for the `for` being flattened, which no `for` inside its body sees.
    [[nodiscard]] cc::optional<walk_mapping> take_walk();

    /// `start + k * step`, folded where its parts are constants, so a walk over a constant range reads as one.
    /// It is `int` arithmetic where no step on the way can overflow, and `uint` arithmetic converted to `int` elsewhere.
    flat_expr_id walked(walk_mapping const& walk, flat_expr_id k, ast::expr_id where);

    /// The bits of a constant `int` or `uint`, for arithmetic that folds in `uint`; none for anything else.
    [[nodiscard]] cc::optional<u32> constant_bits(flat_expr_id value) const;

    /// CHK-415: a range walked in reverse or in steps, its bounds evaluated once, first before last (EVAL-102).
    /// A walk over `..=` is `flatten_inclusive_walk`'s. A `..<` walk of step 1 is the range's own `for`, its variable
    /// `first + end - 1 - k` where it runs in reverse, unless `@unroll(n)` or a stated bound counts it.
    /// Any other runs `k` over `0 ..< count`, its variable the walk's `k`-th value, and counts in `uint`, since a range
    /// whose bounds are more than the largest int apart holds more values than an int counts: `k` is a `uint` there,
    /// and an `int` where `count` is a constant an int holds, or `@max_iterations` bounds it.
    void flatten_walked_for(origin from, ast::stmt_id id, ast::for_stmt const& loop, checker::range_walk const& walk);

    void flatten_for(origin from, ast::stmt_id id, ast::for_stmt const& loop);

    void flatten_stmt(ast::stmt_id id);

    void flatten_expr_stmt(origin from, ast::expr_id value);

    // ---- structs with cases (flatten_struct_cases.cc) ---------------------------------------------------------------

    /// The prelude's function `name` over exactly `parameters`; none where it declares none.
    [[nodiscard]] symbol_id prelude_function(cc::string_view name, cc::span<type_id const> parameters) const;
    /// The `as` from `from` to `to` the current file sees; none where it sees none.
    [[nodiscard]] symbol_id conversion(type_id from, type_id to) const;
    flat_expr_id uint_literal(u32 value, ast::expr_id from);
    flat_expr_id call_named(cc::string_view name, flat_expr_id argument, ast::expr_id from);
    flat_expr_id converted(flat_expr_id value, type_id to, ast::expr_id from);
    flat_expr_id compared(cc::string_view op, flat_expr_id lhs, flat_expr_id rhs, ast::expr_id from);
    /// `make` of `object` where it is substitutable and no block is asked for, and otherwise of a local it is bound to
    /// first, as a block of `type` that leaves with what `make` gives.
    template <class F>
    flat_expr_id over_value(flat_expr_id object, type_id type, ast::expr_id from, bool always_block, F&& make);
    /// CHK-543: the `uint` words of the substitutable `value` of `type`, appended to `words` in the variant region's
    /// order: each scalar a word, a vector by its lanes, a struct by its members and an array by its elements.
    bool encode_words(flat_expr_id value, type_id type, ast::expr_id from, cc::vector<flat_expr_id>& words);
    /// The value of `type` the words from `at` on are the bits of, `at` moved past them.
    flat_expr_id decode_words(cc::span<flat_expr_id const> words, isize& at, type_id type, ast::expr_id from);
    /// The variant field `index` of the substitutable carrier `object` of `carrier`.
    flat_expr_id read_variant(flat_expr_id object, type_id carrier, i32 index, ast::expr_id from);
    /// Whether the substitutable `object` meets the `@when` of case `case_index`: a block that binds the fields it reads.
    flat_expr_id when_test(flat_expr_id object, type_id carrier, i32 case_index, ast::expr_id from);
    /// CHK-541: whether the substitutable `object` is in one of the leaves `tested`.
    flat_expr_id cases_test(flat_expr_id object, type_id carrier, u32 tested, ast::expr_id from);
    /// `x is .glass` and `x is not .glass` (CHK-542).
    flat_expr_id flatten_case_test(ast::expr_id id, ast::case_test const& node);
    /// `x.ior` of a variant field (CHK-543).
    flat_expr_id flatten_variant_read(ast::expr_id id, ast::member const& member);
    /// `value` where it is in `cases`, a guard `SC_SHADER_UNDEFINED` checks with `message` otherwise (CHK-550).
    flat_expr_id guard_cases(flat_expr_id value, type_id carrier, u32 cases, ast::expr_id from, cc::string message);
    /// A check of `condition` that only `SC_SHADER_UNDEFINED` keeps, in the block being written (LEGAL-73).
    void guard(flat_expr_id condition, ast::expr_id from, cc::string message);
    /// `x as material.glass` where `x` may be in other cases too (CHK-550).
    flat_expr_id flatten_case_cast(ast::expr_id id, ast::cast const& node);
    /// CHK-545: a leaf's construction, from one value per parameter of its constructor in parameter order.
    flat_expr_id construct_case(ast::expr_id id, type_id type, symbol_id callee, cc::span<flat_expr_id const> arguments);
    /// CHK-551: a `case` over a struct with cases, as a `case` over the tag, or over the position of the first arm whose
    /// cases hold.
    flat_case flatten_struct_case_parts(ast::case_expr const& node, label_id value_block);
    /// CHK-549: `value` stored into `field`, behind a guard where its range may not hold it.
    flat_expr_id guard_range(flat_expr_id value, member_info const& field, ast::expr_id from);
    /// While a part of a variant field is assigned: that field's expression, read as the local it was decoded into.
    struct substitution
    {
        i32 file = -1;
        ast::expr_id expr = ast::expr_id::none;
        local_id local = local_id::none;
    };
    substitution substituted;
    /// The variant field nearest the root of assignment target `target` that a part of it is assigned, none otherwise.
    [[nodiscard]] ast::expr_id variant_part_of(ast::expr_id target) const;
    /// CHK-543: `x.f0.y = v`, the field decoded into a local, the part assigned there, and the field encoded again.
    bool flatten_variant_part_assign(origin from, ast::assign_stmt const& assign, ast::expr_id field);
    /// The words of variant field `index` of the carrier `object` written with the substitutable `value`.
    bool store_variant(origin from, ast::member const& member, i32 index, flat_expr_id value, ast::expr_id target);
    /// `x.ior = v` and `x.ior op= v` of a variant field, as an assignment to each of its words; false where it failed.
    bool flatten_variant_assign(origin from, ast::assign_stmt const& assign);

    // ---- queries (check/flatten_query.cc) ----------------------------------------------------------------------------

    /// A query of the tree, made where its `let` stands (CHK-553), or a candidate of one, met in its loop (CHK-555).
    /// A name of either stands for an int literal of its type whose value is its position here, which nothing but a
    /// member, a loop or a parameter reads; any other node holding one is a query that escaped (CHK-554).
    struct query_state
    {
        /// For a candidate, the query it is of; -1 for a query.
        i32 query = -1;
        /// A position in `k_geometry_kinds`.
        i32 geometry = 0;
        /// The structure, as a resource stands in for its parameter.
        flat_expr_id world = flat_expr_id::none;
        /// The ray, the flags and the mask, each evaluated once where the `let` stands.
        flat_expr_id ray = flat_expr_id::none;
        flat_expr_id flags = flat_expr_id::none;
        flat_expr_id mask = flat_expr_id::none;
        /// The flags' value, a constant (CHK-553).
        u32 flag_bits = 0;
        /// What `q.hit` reads, which the loop assigns.
        local_id hit = local_id::none;
        /// The statements that declare and assign `hit`, which nothing writes where no `q.hit` reads it.
        cc::vector<flat_stmt_id> hit_writes;
        bool is_hit_read = false;
        /// Its loop is written, and its body is being written.
        bool is_stepped = false;
        bool is_stepping = false;
        /// A candidate's: the form being written, and the target's query or the walk's candidate.
        bool is_native = false;
        local_id handle = local_id::none;
        /// A candidate's in the emulated form: what the walk committed.
        local_id walk = local_id::none;
        /// A candidate's in the native form under `accept_first_hit_and_end_search`: a commit was made (EMIT-278).
        local_id ended = local_id::none;
    };
    cc::vector<query_state> queries;
    /// A query rule was reported, which the escape scan then reports no second time.
    bool is_query_refused = false;

    /// A candidate loop being written: the frame its body is written in, and how its body leaves it.
    struct candidate_loop
    {
        i32 query = -1;
        i32 file = 0;
        ast::stmt_id loop = ast::stmt_id::none;
        /// The frame the `for` stood in, which its body is written in again, once per form.
        frame around;
        /// The block a `break` leaves, around the form being written.
        label_id exit = label_id::none;
        bool is_native = false;
        local_id handle = local_id::none;
        local_id walk = local_id::none;
        local_id ended = local_id::none;
    };
    cc::vector<candidate_loop> candidate_loops;
    /// The native candidate loops whose bodies are being written, innermost last: an exit past one aborts it.
    cc::vector<i32> open_native_loops;

    /// The position in `queries` that `value` stands for; -1 where it is no query's or candidate's literal.
    [[nodiscard]] i32 query_of(flat_expr_id value) const;
    /// CHK-553: `let q = world.query(r, …)`, which binds `q` and writes nothing but its arguments.
    void flatten_query_let(origin from, ast::stmt_id id, ast::let_stmt const& let);
    /// CHK-555, EMIT-276, EMIT-277: the candidate loop as the two forms of a trace.
    void flatten_candidate_loop(origin from, ast::stmt_id id, ast::for_stmt const& loop);
    /// CHK-557 to CHK-559: a member of a candidate or a query, read or called.
    flat_expr_id flatten_query_member(ast::expr_id id, target const& where);
    /// The loop's body for the candidate `values[0]`: the target's query, or the walk's candidate.
    flat_expr_id call_candidate_body(ast::expr_id id, i32 loop, cc::span<flat_expr_id const> values);
    /// EMIT-278: before a leave of `target` from a native candidate loop's body, the abort of every loop it leaves;
    /// `target` none for the tree's own return.
    /// The leave's `value`, where it has one, is evaluated into a local first, since it may read the candidate.
    void abort_crossed(origin from, label_id target, flat_expr_id* value = nullptr);
    /// The prelude's internal `name`, inlined over `arguments` as a block; `none` where it failed.
    flat_expr_id query_helper(ast::expr_id id,
                              cc::string_view name,
                              cc::span<flat_expr_id const> arguments,
                              cc::span<i32 const> handed = {});
    /// CHK-554: a node of the tree that holds a query or a candidate, which is one that escaped.
    void judge_queries();
    /// Reports `kind` at `at` of the file being written, once however many trees inline it, and fails the tree
    /// without a second diagnostic; always `none`.
    flat_expr_id refuse_query(diagnostic_kind kind, origin at, cc::string detail);

    /// Far beyond any program; it bounds the work on a tree the check pass should never have let through.
    static constexpr isize k_max_inline_depth = 256;
};
} // namespace sgl::check::impl
