#pragma once

#include <clean-core/error/optional.hh>
#include <clean-core/string/string_view.hh>
#include <shaped-graphics-language/fwd.hh>
#include <shaped-graphics-language/source/source_span.hh>

/// How bad a diagnostic is for the *user's program*; parsing itself never fails.
enum class sgl::severity : sgl::u8
{
    /// The language forbids this, but there is one reasonable reading and the tree carries it.
    /// A development build continues past it; a production build treats it as an error.
    normal_error,
    /// No reasonable reading exists, so whatever depends on this node must not be trusted.
    fatal_error,
    /// Legal and almost certainly not what was meant.
    warning,
};

/// What went wrong, as a closed set.
/// Each kind has a stable kebab-case name, which is what a user sees, suppresses and searches for.
enum class sgl::diagnostic_kind : sgl::u8
{
    tab_in_indentation,
    unknown_character,
    undelimited_string,
    missing_string_end,
    unknown_escape,
    stray_dollar,
    underindented_string_content,
    reserved_string_opener,

    missing_closer,
    unmatched_closer,
    empty_block,
    unattached_attribute,
    misplaced_attribute,
    spaced_attribute_arguments,
    nested_continuation,

    expected_expression,
    unexpected_token,
    mixed_operators,
    /// A `not` anywhere but on the last operand of its run, where what it negates is a guess.
    misplaced_not,
    non_monotone_comparison,
    chained_range,
    operator_needs_spaces,
    unknown_operator,
    /// `!`, `?` and every postfix operator: spellings kept free for later.
    reserved_operator,
    semicolon_in_parens,
    double_colon,
    bare_range,
    malformed_number,
    underscore_in_number,

    /// What follows is the AST pass's: the form tree was fine and the language has no reading for it.
    expected_declaration,
    expected_member,
    expected_case_arm,
    expected_name,
    /// A declaration, a field or a parameter named by a reserved name, whose meaning is fixed: `enum void:`.
    reserved_name,
    expected_pattern,
    expected_parameter,
    expected_body,
    declaration_not_allowed_here,
    /// A second `module`, or one that is not the first declaration of its file.
    misplaced_module,
    /// The owner has no such member: a method in a `binding`, a field in an `enum`, a case in a `struct`.
    member_not_allowed_here,
    default_not_allowed_here,
    named_only_not_allowed_here,
    missing_parameter_list,
    signature_out_of_order,
    duplicate_signature_list,
    stray_else,
    mixed_struct_type,
    misplaced_splat,
    /// A splat as the left operand of an operation in a list element: `..a + b`, meaning `..(a + b)`.
    splat_of_an_operation,
    misplaced_attribute_on_expression,
    /// An assignment, a `let`, an `if` or a declaration where a value was expected.
    statement_in_expression,
    /// Keywords that head nothing together, such as `mut` without `let`.
    unexpected_keyword,
    /// A keyword followed by `:` or `=`, where a name stands: a member or a parameter called `type`.
    keyword_as_name,
    /// A keyword form holding more expressions than it takes: `return a, b`, `continue x`.
    too_many_arguments,
    for_takes_name_in_range,
    assert_takes_condition_and_message,
    print_takes_one_message,
    /// A spelling that is reserved and has no meaning yet: `f(x){…}`, and an expression that owns a block.
    unsupported_syntax,
    /// An expression statement that is neither a call nor a jump; a warning, since it is legal and never meant.
    /// No statement is exempt: a block hands a value on through `yield`, `return` or `break`, never by ending in it.
    no_effect,
    /// A `yield` whose nearest enclosing body is that of a `fun`, which is left with `return`.
    yield_in_function,
    /// A `return` in the block of an arrow lambda, which hands its value on with `yield`.
    return_in_lambda,
    /// An object element that is not `name`, `name = value` or `..splat`.
    expected_object_element,
    /// A `yield` with a `loop:` between it and its value block; a `loop` is left with `break value`.
    yield_in_loop,
    /// A `yield` that is the whole one-line body of an arm, an arrow lambda or a property; a warning.
    /// The `=>` already says where the value is, so the value is read as if the keyword were not there.
    redundant_yield,
    /// A jump with nothing to leave.
    /// A `yield` with neither a value block nor a `fun` around it, a `return` with no `fun` around it,
    /// and a `break` or a `continue` with no loop around it inside its function.
    jump_without_target,
    /// A `return` that is the whole one-line body of an arrow lambda: `x => return x` is written `x => x`.
    redundant_return,

    /// What follows is the check pass's: the AST was fine, and names and types are not.
    /// A construct the language has and this compiler does not carry yet; never a guess at its meaning.
    unsupported_yet,
    unknown_name,
    /// A struct without such a field, a binding without such a member, or a type that has no members at all.
    unknown_member,
    no_matching_overload,
    /// Two candidates take exactly these argument types.
    ambiguous_overload,
    type_mismatch,
    /// An `as` whose type is an arithmetic run, `x as float - y`: `as` binds looser than arithmetic (CHK-411).
    as_precedence,
    /// A symbol that needs itself to be compiled.
    dependency_cycle,
    /// A `use` that names a module no file of the library declares.
    unknown_module,
    /// Modules that `use` each other in a loop, which a module compiled on its own could not resolve.
    module_cycle,
    /// A `use` of the module its own file belongs to, whose names that file sees already.
    use_of_own_module,
    /// A `@builtin` declaration whose name the compiler does not know, or knows as the other kind of declaration.
    unknown_builtin,
    opaque_struct_needs_builtin,
    /// A member of a binding, read in a function whose `{...}` list does not name that binding.
    binding_not_listed,
    /// An object that leaves a field of the struct it converts to unnamed.
    missing_field,
    /// An object that names a field the struct it converts to does not have.
    unknown_field,
    /// An object that names one field twice.
    duplicate_field,
    /// A name declared twice in one scope, unless every declaration of it is a function.
    duplicate_declaration,
    invalid_entry_point,
    /// A name that stands for something its position does not take: a function where a type is expected.
    wrong_kind_of_name,
    /// A buffer of a builtin its host type places otherwise, with no `@padding` to say which layout it means (CHK-532).
    padding_not_stated,
    /// An index computed from data into a local array whose `let` states no `@indexed` (CHK-538).
    indexing_not_stated,
    /// A field, a binding member or a parameter without a type.
    missing_type,
    /// An attribute the compiler knows, with arguments it does not take.
    invalid_attribute_arguments,
    /// A function that returns a value, with a path through its body that ends without a `return`.
    missing_return,
    /// A function that calls itself, directly or through others; every call is inlined, so none can.
    recursive_call,
    /// An assignment to what is no mutable local and no member of one.
    not_assignable,
    /// A read of a `let mut` declared without a value, on a path where nothing has assigned it yet.
    read_before_assignment,
    /// A statement after a jump in its list, which never runs; a warning.
    unreachable_code,
    /// A `case` that neither names every case of its enum nor carries a `_`.
    non_exhaustive_case,
    /// Two arms of one `case` that name one case of the enum.
    duplicate_case_pattern,
    /// Two cases of one level of a struct with cases whose `@when`s one value satisfies (CHK-546).
    overlapping_cases,
    /// An arm of a `case` that is a value and that neither produces one nor exits.
    missing_value_in_arm,
    /// A form some backend lacks, used where no `require` grants its feature.
    needs_feature,
    /// A `require` of a name that is no feature a shader can use.
    unknown_feature,
    /// An entry point that uses a feature it does not declare: not by its file, a binding it lists, or its own body.
    feature_not_declared,
    /// A `require` in a body that nothing needed; a warning.
    unused_require,
    pixel_stage_ignores_view,
    /// A generic function nothing instantiates, so only its names were checked; a warning.
    generic_not_instantiated,
    /// A function reached from an entry point of a stage its `@stages` leaves out, `sample` in a compute shader.
    stage_not_allowed,
    /// A `pipeline` whose stages do not fit together, or a setting that names no field or has a value it cannot.
    invalid_pipeline,
    /// A ray type whose trace reaches a shader that traces it again, which a pipeline's derived depth cannot bound.
    recursive_trace,
    /// A query or a candidate somewhere other than where its `let` or its loop put it (CHK-554).
    query_escapes,
    /// A query's `candidates` anywhere but behind the `in` of the one loop in the block of its `let` (CHK-555).
    query_traversal_misplaced,
    /// A query's `hit` read before its candidate loop is over, or of a query without one (CHK-559).
    query_hit_too_early,
    /// A declaration, a local or a parameter whose name would hide a `@shadowable(false)` symbol.
    shadows_unshadowable,
    /// A test that reads a parameter, a local or a binding member of the function it stands in; it runs on its own.
    test_captures_runtime_value,
    /// A test whose last code line is no check, so it could pass without having checked anything.
    test_must_end_in_check,
    /// A test that ran, and did not pass: a false check, a false assert, or a run that ended another way.
    test_failed,
    /// An `@expect` whose diagnostic did not occur in its test.
    unmet_expectation,
    /// A type scope that holds two kinds of thing under one name: a field and a method, a property and a method.
    member_name_clash,
    /// `a.foo` whose target is no property, or `a.foo()` whose target is one.
    call_spelling,
    /// A number literal where one type is expected that cannot hold it exactly.
    literal_not_representable,
    /// A literal converted to `T` by a function of `T`'s name that returns another type.
    literal_conversion_result,
    /// An operator over integer literals alone that only an operator of another type takes, or `/` and `%` over them.
    literal_needs_type,
    /// A shift whose count is a constant outside 0 to 31, which can only be a mistake.
    shift_out_of_range,
    /// A call of constants that has no value, or an integer divided by a constant zero: wrong on every run.
    constant_without_value,
    /// A `for` over `first ..= last` whose constant `first` is past its constant `last`, which has no behaviour (CHK-579).
    empty_inclusive_range,
    /// A constant whose value its type cannot hold, which WGSL refuses when it creates the shader.
    constant_not_representable,
    /// A texture method called without its sampler, on a texture whose binding member names none by `@sampler`.
    missing_sampler,
    /// An argument a target takes only as a constant, such as a texel offset, given a value computed at run time or a
    /// constant outside the range the targets take.
    invalid_constant_argument,
    /// A barrier, or a call that takes derivatives, where some invocations of its group may not arrive.
    non_uniform_control_flow,
    /// An index into a binding array that may differ between invocations, and is not marked `nonuniform`.
    non_uniform_index,
    /// A `nonuniform` mark on an index the check pass proves uniform wherever the program reaches it, which pays for
    /// nothing; a warning.
    needless_nonuniform,
    /// An unmarked index into a binding array the check pass can prove neither uniform nor varying.
    unproven_index,
    /// An unmarked index into a binding array of a function that some calls reach with a uniform value and some with
    /// one that is not.
    mixed_index,
    /// A `uniform` mark on an index the check pass proves varying.
    uniform_index_varies,
    /// A `@per_draw` member that a vertex stage returns a value of which may differ between the invocations of a draw.
    non_uniform_per_draw,
    /// An entry point whose flat tree, with every call inlined, nests deeper than the compiler walks.
    nesting_too_deep,
    /// A compile's value for a name no option has, of another type than the option's, or for a name given twice.
    invalid_option,
    /// An unrolled `for` that would write more copies of its body than the compiler writes, which stays a loop; a warning.
    unroll_too_long,
    /// A function body in a target's own text that breaks a rule of where it stands or what it names (CHK-427).
    invalid_target_text,
    /// A float compared with itself in code an entry point compiles at `@float(.fast)`, a NaN test it may fold (CHK-436);
    /// a warning.
    nan_test_at_fast,
    /// A `discard` in a pixel stage with `@early_depth_test`, which keeps the depth the tests wrote (CHK-566); a warning.
    early_depth_keeps_discarded,
    /// `T.nan` or `T.infinity` where the float guarantee is `@float(.fast)`, which may assume neither arises (CHK-563).
    non_finite_at_fast,
    /// A stated workgroup size that leaves lanes of a wave idle, that no webgpu device runs, or that is shaped against
    /// the body's indexing (CHK-521); a warning.
    workgroup_wastes_lanes,
    // A kind added after `workgroup_wastes_lanes` moves `k_last_diagnostic_kind`.
};

namespace sgl
{

/// The stable kebab-case name of a kind, e.g. "undelimited-string".
[[nodiscard]] cc::string_view to_string(diagnostic_kind kind);

/// One sentence a reader understands without knowing the kind's name, e.g. "a bracket that is opened and never closed".
/// It is what a diagnostic says when the pass that reported it has no detail of its own.
[[nodiscard]] cc::string_view summary_of(diagnostic_kind kind);

[[nodiscard]] severity default_severity_of(diagnostic_kind kind);

/// The last kind of the enum, so a loop over every kind ends there.
inline constexpr auto k_last_diagnostic_kind = diagnostic_kind::workgroup_wastes_lanes;

/// The kind `to_string` spells as `name`; none where no kind is spelled so.
[[nodiscard]] cc::optional<diagnostic_kind> diagnostic_kind_named(cc::string_view name);

} // namespace sgl

struct sgl::diagnostic
{
    diagnostic_kind kind;
    severity level;
    /// Never empty for a kind that names a character or a token; may be empty at end of file.
    source_span where;

    constexpr bool operator==(diagnostic const&) const = default;
};
