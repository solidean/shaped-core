#pragma once

#include <clean-core/container/map.hh>
#include <clean-core/container/set.hh>
#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/function/function_ref.hh>
#include <clean-core/string/string.hh>
#include <clean-core/string/string_view.hh>
#include <shaped-graphics-language/ast/file_ast.hh>
#include <shaped-graphics-language/builtins/ids.hh>
#include <shaped-graphics-language/check/features.hh>
#include <shaped-graphics-language/interpret/scalar.hh>
#include <shaped-graphics-language/syntax/parsed_file.hh>

/// Everything the compiler knows about a builtin, in ONE record per builtin.
///
/// C++ is the source of truth: `prelude/builtins.sgl` is `registry::prelude_text()`, committed and checked.
/// A record's signature is SGL source text, and the text the normal parser reads is all there is to it.
/// What `finalize` fills in — a name, the parameter types — is read back from that parse, never stated a second time.
/// libs/graphics/shaped-graphics-language/docs/adding-a-builtin.md is the walk-through.

/// The three text formats; the two HLSL targets spell every builtin alike, but for what `is_vulkan` tells apart.
enum class sgl::builtins::language : sgl::u8
{
    hlsl,
    wgsl,
    msl,
};

/// How tightly a written expression holds together, loosest first; the same ladder in every target so far.
enum class sgl::builtins::precedence : sgl::u8
{
    /// `&`, `|`, `^` and the shifts, which bind differently in every target: parenthesized wherever they are embedded.
    bitwise,
    logical_or,
    logical_and,
    /// `<` and `==`, which no target chains.
    comparison,
    additive,
    multiplicative,
    /// A negative literal, a prefix operator.
    unary,
    /// A name, a call, a construction, a member access: whatever needs no parentheses anywhere.
    primary,
};

/// A piece of target text and how tightly it binds, so that whoever embeds it knows whether it needs parentheses.
struct sgl::builtins::written
{
    cc::string text;
    precedence binds = precedence::primary;
    /// Statements the target needs ahead of the one that holds the call, such as HLSL's `InterlockedAdd`, which gives
    /// the value before through an out parameter; `text` then reads what they left.
    cc::vector<cc::string> lines;
};

/// What a custom writer is given: the arguments already written, in order, and the registry for a type's spelling.
struct sgl::builtins::call_context
{
    language target = language::hlsl;
    /// HLSL for vulkan, whose DXC lowers some of HLSL's calls to no SPIR-V, which the text then states itself.
    bool is_vulkan = false;
    /// HLSL for dx12 that reorders through NVAPI's shader extensions, the `nvapi` fill (EMIT-265).
    bool reorders_through_nvapi = false;
    /// The entry point's traces see opacity micromaps (EMIT-184); where they do not, a trace forces no 2 states.
    bool states_micromaps = false;
    /// The entry point's float guarantee is `.precise` or stricter, so a product is written in its fixed order (EMIT-281).
    bool is_precise = false;
    /// As `is_precise`, on a device whose driver folds a float's round trip through a narrower one, so a conversion to
    /// a half is written where it cannot (EMIT-282).
    bool keeps_narrowing_rounded = false;
    cc::span<written const> arguments;
    /// Each argument's type as the target spells it, for a record with a `helper`; empty for any other.
    cc::span<cc::string const> argument_types;
    registry const& builtins;
    /// The record's `spelling::data`, which lets one writer serve a family of records.
    u32 data = 0;
    /// A fresh name of the text, for a local that `written::lines` declares; none where no text is being written.
    cc::function_ref<cc::string(cc::string_view)> mint = {};
    /// The call's result type as the target spells it, for such a local; empty where no text is being written, and
    /// for a result of no builtin type but the prelude struct of `function_record::gives_prelude_struct`.
    cc::string_view result_type;
    /// MSL: the per-instance hit-group offsets of the acceleration structure the first argument names, which a trace
    /// finds its closest hit's record by (EMIT-139); empty where that argument is no acceleration structure.
    cc::string_view hit_offsets;
    /// The entry point holds a `@coherent` member, whose writes a barrier publishes to the whole dispatch (EMIT-150).
    bool is_device_coherent = false;
    /// Under the `nvapi` fill, a hit object's invocation: the acceleration structure its `trace_hit` traced, which NVAPI
    /// invokes it through (EMIT-265); empty for every other call.
    cc::string_view invoked_structure;
    /// The entry point is a pixel stage, whose helper invocations run its atomics without effect (EMIT-162).
    bool is_pixel_stage = false;
    /// The entry point's `atomic[float]`s are the target's own float atomics, which add in one instruction: the
    /// request said the device has one, and the target can say it (vulkan, metal).
    bool native_float_atomics = false;
};

/// What a helper writer is given: the target, and each argument's type as the target spells it.
struct sgl::builtins::helper_context
{
    language target = language::hlsl;
    /// HLSL for vulkan.
    bool is_vulkan = false;
    /// As `call_context::is_precise`.
    bool is_precise = false;
    cc::span<cc::string const> argument_types;
    /// The record's `spelling::data`.
    u32 data = 0;
};

/// What every intersector, function table and intersection function of an MSL compile closes its tags with.
/// The file defines `sgl_motion` once (EMIT-139): the motion tags in a package that takes `SOFTWARE_TRACE`, and nothing elsewhere.
/// `sgl_motion_time(t)` beside it is the time argument a tagged `intersect` takes, and nothing where the tags are.
/// The tags double a static scene's traversal on Apple GPUs, and only such a package is bound a structure that moves.
#define SGL_MSL_MOTION_TAGS " sgl_motion"

namespace sgl::builtins
{
using custom_writer = written (*)(call_context const&);
/// A function the text declares once, ahead of the entry point, for a call the target cannot write as one expression.
/// Empty for a target that needs none; two calls needing the same text get it once, so a helper may be an overload.
using helper_writer = cc::string (*)(helper_context const&);
/// Whether a custom writer may hand back `written::lines` in this language.
using lines_predicate = bool (*)(language);

[[nodiscard]] inline bool is_hlsl(language l)
{
    return l == language::hlsl;
}
[[nodiscard]] inline bool is_msl(language l)
{
    return l == language::msl;
}
[[nodiscard]] inline bool is_not_wgsl(language l)
{
    return l != language::wgsl;
}

/// Appends the result's scalars to `out`.
/// `in` holds the scalars of every argument, one argument behind the other.
/// The interpreter has checked their number and kind against the parameter types before it calls, and checks the result's after.
/// So one evaluator serves a whole family: `in.size() / 2` is the width of a componentwise binary operation.
using evaluator = void (*)(cc::span<check::scalar const> in, cc::vector<check::scalar>& out);

/// Why the call has no behaviour for these arguments, or empty when it has one; given what an evaluator is given.
/// A value no correct shader produces is left undefined on every target, and this is how the interpreter reports it.
using undefined_check = cc::string_view (*)(cc::span<check::scalar const> in);
} // namespace sgl::builtins

enum class sgl::builtins::spelling_kind : sgl::u8
{
    /// `name(a, b)`.
    call,
    /// `a op b`.
    infix,
    /// `op a`.
    prefix,
    /// Whatever `spelling::custom` writes.
    custom,
};

/// The last argument of a call, which WGSL judges alone where it is constant, whatever stands beside it.
enum class sgl::builtins::judged_operand : sgl::u8
{
    none,
    /// A shift's count, which is 0 to 31 (CHK-270).
    shift_count,
    /// An integer divisor, no component of which is zero (CHK-311).
    divisor,
};

/// The argument a call writes through, a local of the caller, whose value then differs between invocations as the call
/// says (CHK-283).
enum class sgl::builtins::written_argument : sgl::u8
{
    none,
    /// The first, a ray query, which a trace or a step advances: it holds what its arguments and the control flow made.
    first,
    /// The one past its signature (`takes_element`), a payload or a callable's parameter: other shaders write it back.
    element,
};

/// PROTOTYPE (libs/graphics/shaped-graphics-language/docs/spec/incubator/autodiff.md): how a derivative passes through a
/// call of a builtin that gives a float and takes one, which `state_derivatives` states for each.
enum class sgl::builtins::derivative_kind : sgl::u8
{
    /// Nobody said; a registry test refuses it for a builtin that can carry a derivative.
    unstated,
    /// What it gives is no function of its arguments a derivative follows: an atomic's update, a workgroup's load.
    none,
    /// Constant between the points where it jumps, so its tangent is zero: `floor`, `step`.
    zero,
    /// Linear in its float arguments: its tangent is the call of their tangents, and its transpose a call of its shape.
    linear,
    /// A rule of the differentiator's own, written once for both modes.
    rule,
    /// A rule going forward; reverse mode refuses it, since its transpose needs which lane of the quad or the subgroup
    /// each invocation is, which no function is told.
    forward_only,
    /// Differentiable, with no rule written yet, which a derivative refuses as `unsupported-yet`.
    not_yet,
};

/// What a mark on an index into a binding array says of it (CHK-300).
enum class sgl::builtins::index_mark : sgl::u8
{
    none,
    /// `uniform i`: the author says the index is the same in every invocation, where the compiler cannot prove it.
    uniform,
    /// `nonuniform i`: the index may differ between invocations, which the hardware is told and pays for.
    nonuniform,
};

/// How every target writes a call of one builtin function.
struct sgl::builtins::spelling
{
    spelling_kind kind = spelling_kind::call;
    /// The function name of a `call`, where empty means the SGL name; the operator of an `infix` or a `prefix`.
    cc::string text;
    /// A `call` under another name in one language: `.hlsl = "lerp"`.
    cc::string hlsl;
    cc::string wgsl;
    cc::string msl;
    /// How the result of an `infix` binds.
    precedence binds = precedence::primary;
    custom_writer custom = nullptr;
    /// How HLSL for vulkan writes the call instead, whatever `kind` says, where DXC's SPIR-V of the usual spelling would
    /// not mean what SGL's call does; it is given each argument's type.
    custom_writer hlsl_vulkan = nullptr;
    helper_writer helper = nullptr;
    /// True in every language where `custom` may hand back `written::lines`; a writer that ever does must set it.
    /// Such a call cannot stand where it is evaluated more than once, such as a `while` condition.
    lines_predicate writes_lines = nullptr;
    /// Whatever `custom` and `helper` read to tell the records they serve apart, such as which texture call it is.
    u32 data = 0;
    /// Every name `custom` and `helper` write in one language besides the arguments: a function called or declared, a
    /// scope reached into.
    /// A name of the program spelled alike would hide it, so the emitter spells none so (EMIT-15).
    /// A type the target predeclares need not stand here, since its reserved words hold it already.
    cc::span<cc::string_view const> hlsl_names;
    cc::span<cc::string_view const> wgsl_names;
    cc::span<cc::string_view const> msl_names;
};

/// Where a value of a builtin type lands in a constant block; a size of 0 means it has no place in one.
struct sgl::builtins::block_layout
{
    i32 size = 0;
    i32 alignment = 0;
};

struct sgl::builtins::type_record
{
    /// The declaration as SGL source, without `@builtin`: `struct mat4`, or `struct float3:` and its field lines.
    cc::string declaration;
    /// Zero or more whole `///` lines, without the line break of the last one.
    cc::string doc;

    cc::string hlsl;
    /// HLSL for vulkan, where it is not `hlsl`: a type DXC has no SPIR-V for, which the text spells as SPIR-V's own.
    cc::string hlsl_vulkan;
    /// HLSL for dx12 under an `nvapi` fill, where it is not `hlsl`: the type as `nvHLSLExtns.h` declares it (EMIT-265).
    cc::string hlsl_nvapi;
    cc::string wgsl;
    cc::string msl;
    /// The HLSL spelling of a local whose flags are known constants, as `RayQuery<RAY_FLAG_FORCE_OPAQUE>`; none where its type takes none.
    cc::string (*hlsl_flagged)(u32 flags) = nullptr;

    /// HLSL packs by rows of 16: a value starts a fresh row when its alignment is 16, or when it does not fit the rest of this one.
    block_layout hlsl_layout;
    block_layout wgsl_layout;
    block_layout msl_layout;

    /// A value is `leaf_count` scalars of `leaf_kind`; a `mat4` is 16, column by column.
    check::value_kind leaf_kind = check::value_kind::none;
    i32 leaf_count = 0;

    /// May be a member of a struct that crosses a stage edge.
    /// A bool crosses none in WGSL; an int crosses only flat, which the check pass holds it to (CHK-273).
    bool crosses_edges = false;

    /// What a device needs for a value of it, which an entry point holding one needs too (CHK-382).
    check::feature_set features;

    /// A value of function bodies alone, which no GPU memory and no stage edge holds yet (CHK-397).
    /// The detail of what refuses one says why: `mat3`'s layout in memory is not decided.
    cc::string_view local_only_reason;

    /// Read back from the declaration by `finalize`.
    cc::string name;

    [[nodiscard]] cc::string_view spelled_in(language l) const;
};

struct sgl::builtins::function_record
{
    /// The signature as SGL source, without `@builtin`: `@pure fun mix(a: float3, b: float3, t: float) -> float3`.
    /// `@pure`, `@operator("…")`, `@stages(…)` and `@internal` stand in this text and nowhere else.
    /// `@internal` marks a step only the prelude calls, which no lookup from the program finds (CHK-323).
    cc::string signature;
    /// Zero or more whole `///` lines, without the line break of the last one.
    cc::string doc;
    evaluator evaluate = nullptr;
    /// Of a half overload whose evaluator rounds once from the f64 itself: the same function rounded to a float, what a
    /// target that keeps a half at a float's precision gives, which a bounding run reaches at `.fast` (EVAL-6).
    evaluator at_float_precision = nullptr;
    /// Empty for a builtin defined for every argument; otherwise the interpreter asks it before evaluating.
    undefined_check undefined_when = nullptr;
    /// Why WGSL refuses a call whose every argument is constant although EVAL gives it a value, such as an int sum
    /// outside the ints; empty where WGSL folds it (CHK-312).
    /// Given what an evaluator is given, and asked only where `undefined_when` found nothing.
    undefined_check unrepresentable_when_constant = nullptr;
    /// The argument the check pass judges alone where it is constant.
    judged_operand judged_last = judged_operand::none;
    spelling write;
    /// A texture method called without its sampler, which the texture's `@sampler` supplies at the call (CHK-279).
    /// The flattener calls this record instead, with the sampler inserted after the coordinate; `none` for every other.
    builtin_id with_default_sampler = builtin_id::none;
    /// Takes screen-space derivatives implicitly, as a sample that picks its own level does.
    /// So every pixel of the quad reaches the call together (CHK-282).
    bool uses_derivatives = false;
    /// A texture or image call, whose `write.data` packs what it is (`texture::call`); the interpreter reads the
    /// texels the run binds rather than evaluate it (EVAL-120).
    bool is_texture_call = false;
    /// Waits for every thread of the workgroup, so every one of them reaches the call or none does (CHK-282).
    bool is_barrier = false;
    /// Updates its first argument, an atomic, in one step (EVAL-93): the evaluator is given the atomic's value and then
    /// the other arguments, and gives what the atomic holds after; the call gives what it held before, or nothing.
    bool is_atomic = false;
    /// Gives a struct the registry declares as prelude text, which no registry type names: the check pass resolves it as
    /// it resolves the prelude, and the interpreter builds the value itself, which only an atomic's weak
    /// compare-exchange does so far.
    bool gives_prelude_struct = false;
    /// Takes a number literal only at its default type, as `as` does, so `T(x)` never reaches a conversion `x as T`
    /// has not (CHK-396).
    bool takes_literal_at_default = false;
    /// Stores a texel of its first argument, an image, which MSL fences before the same thread reads it (EMIT-151).
    bool is_image_store = false;
    /// Loads or stores this many 32-bit words of its first argument, `bytes`, at its second, a byte offset; 0 for any
    /// other builtin.
    /// The interpreter reads and writes the memory itself rather than evaluate the call (EVAL-97).
    i32 bytes_words = 0;
    /// Of those, a store: its third argument is the value written.
    bool is_bytes_store = false;
    /// Exchanges values between the invocations of a subgroup, so every one of them reaches the call or none does, and
    /// what it gives differs within a workgroup (CHK-377).
    bool is_subgroup_operation = false;
    /// A step or a read of a `ray_query`, which `spelling::data` names as a `query_op`.
    bool is_ray_query = false;
    /// Of those, one whose result is the same in every invocation of the subgroup, a vote, a reduction or a broadcast,
    /// so its value is unproven rather than varying whatever its argument is (CHK-399).
    bool agrees_in_subgroup = false;
    /// A subgroup operation within a quad, which a compute stage forms along one axis (CHK-380).
    bool is_quad_operation = false;
    /// Of those, one every invocation of the quad agrees on, its helpers included: `quad_any` and `quad_all` (CHK-533).
    /// A branch on it keeps a derivative in uniform control flow, since each quad goes one way whole.
    bool agrees_in_quad = false;
    /// `workgroup_uniform_load`: a barrier whose argument is workgroup memory and whose result is uniform (CHK-374).
    bool is_uniform_load = false;
    /// Gives what differs between the invocations of a stage whatever its arguments are: a ray-tracing stage's launch
    /// index, its ray and its hit (CHK-283).
    /// The size of the launch is the same in all of them, and gives no such thing.
    bool differs_between_invocations = false;
    written_argument writes_through = written_argument::none;
    /// The second argument is a lane, a mask or a delta, a constant `int` from 0 to below this (CHK-378); 0 for a call
    /// without one.
    i32 constant_lane_below = 0;
    /// `uniform i` and `nonuniform i`: its argument, marked as an index into a binding array (CHK-300).
    index_mark mark = index_mark::none;
    /// Takes one argument more than its signature names, of a struct of the program: a stream's `emit` its vertex, of
    /// the type the stream holds (CHK-303), and a trace its payload, which the call writes through (CHK-329).
    bool takes_element = false;
    /// What a device needs to run a call of it: an entry point that reaches one needs it too, and declares it (CHK-322).
    check::feature_set features;
    /// What a pixel stage that reaches it needs beside `features`: the strong compare-exchange's `helper_lane_query`
    /// (EMIT-163).
    check::feature_set pixel_features;
    /// Takes, past its signature, the position of its acceleration-structure argument among the acceleration members
    /// of the entry point's binding list, which flatten appends as an int: the emulated trace's root (CHK-325).
    bool takes_acceleration_index = false;
    /// Takes, past its signature and ahead of its payload, the ray's time, which MSL places what moves at (EVAL-130).
    bool takes_ray_time = false;
    /// Gives a value only a local may hold, which a target declares without an initializer: `RayQuery<…> q;`.
    /// The call itself writes nothing, and a local it initializes is never copied.
    bool declares_only = false;
    /// Where its argument at this position is a constant, the local its first argument names takes it into its type
    /// (`type_record::hlsl_flagged`); -1 for none.
    i32 flags_argument = -1;
    /// Impure only for what its value depends on, with no effect: a call of it whose value nothing reads may go.
    /// It stays impure, since moving it would read state that may have changed in between.
    bool reads_only = false;
    /// PROTOTYPE (autodiff): how a derivative passes through it; `unstated` until `state_derivatives` runs.
    derivative_kind derivative = derivative_kind::unstated;
    /// Called by a test alone, which it states what the run binds or which lane runs to (EVAL-127, EVAL-140).
    /// No target writes it, so an entry point that reaches one is `stage-not-allowed` (CHK-512).
    bool is_test_only = false;

    /// Read back from the signature by `finalize`.
    cc::string name;
    /// Each parameter's type as the signature spells it: a builtin type's name, or a resource pattern such as
    /// `out image_2d[float4]`, which the check pass matches by the same spelling.
    cc::vector<cc::string> parameters;
    /// Parallel to `parameters`: a named-only parameter's name, empty for a positional one.
    /// Two records whose types agree are still two overloads when these differ: `.level: float` and `.bias: float`.
    cc::vector<cc::string> named_only;
    /// `none` for a function that gives nothing, which only one with an effect can be.
    builtin_type_id result = builtin_type_id::none;

    /// The name a `call` has in `l`.
    [[nodiscard]] cc::string_view called_in(language l) const;
    /// `spelling::hlsl_names` and its siblings, by language.
    [[nodiscard]] cc::span<cc::string_view const> names_in(language l) const;
    /// True for the name a `call` has in `l`, and for every name of `names_in(l)`: a name of the program must not be it.
    [[nodiscard]] bool writes_name(language l, cc::string_view name) const;

    /// Whether where a call of it stands is constrained, so an editor shows it as it shows a control keyword.
    /// A flag that adds such a constraint joins here.
    [[nodiscard]] bool constrains_control_flow() const
    {
        return uses_derivatives || is_barrier || is_atomic || is_subgroup_operation;
    }
};

/// One piece of the generated file, in the order it was registered.
struct sgl::builtins::registry_item
{
    enum class kind_t : u8
    {
        comment,
        type,
        function,
        /// Plain SGL the generated file holds as it is, such as a struct with fields that a builtin's signature names.
        /// It is no builtin: the check pass and every emitter take it as they take a program's own.
        declaration,
    };
    kind_t kind = kind_t::comment;
    /// A position in `types` or `functions`; -1 for a comment and a declaration.
    i32 index = -1;
    /// A comment's text, or a declaration's.
    cc::string comment;
};

/// A value: built by `make_registry`, and nothing registers itself into it.
struct sgl::builtins::registry
{
    cc::vector<type_record> types;
    cc::vector<function_record> functions;
    cc::vector<registry_item> items;
    /// Every overload of a name, in registration order; filled by `finalize`, which is when a record learns its name.
    cc::map<cc::string, cc::vector<builtin_id>> functions_by_name;
    /// The overloads whose name, parameters and named-only names hash alike (`signature_hash`); filled by `finalize` too.
    cc::map<u64, cc::vector<builtin_id>> functions_by_signature;
    /// Per language, every name a function writes there, which `function_record::writes_name` takes one record at a time.
    /// Filled by `finalize` too.
    cc::set<cc::string> written_names[u8(language::msl) + 1];

    builtin_type_id add(type_record record);
    builtin_id add(function_record record);
    /// A `//` comment block of the generated file, behind an empty line; `text` is whole lines without the last line break.
    void add_comment(cc::string_view text);
    /// One plain declaration of the generated file, behind an empty line; `text` is SGL source, doc comments included.
    void add_declaration(cc::string_view text);

    /// What `finalize` parsed `prelude_text()` into, kept so the driver's prelude takes it rather than parsing it twice.
    parsed_file parsed;
    ast::file_ast parsed_ast;

    /// Parses `prelude_text()` with the normal parser and fills what every record reads back from it.
    /// Every record must parse to exactly one declaration without a diagnostic, and every type a signature names must be registered.
    void finalize();

    [[nodiscard]] type_record const& at(builtin_type_id id) const { return types[index_of(id)]; }
    [[nodiscard]] function_record const& at(builtin_id id) const { return functions[index_of(id)]; }
    [[nodiscard]] bool is_known(builtin_type_id id) const { return is_valid(id) && index_of(id) < types.size(); }
    [[nodiscard]] bool is_known(builtin_id id) const { return is_valid(id) && index_of(id) < functions.size(); }

    /// `none` for a name no type was registered under.
    [[nodiscard]] builtin_type_id find_type(cc::string_view name) const;
    /// The overload of `name` that takes exactly `parameters`, named-only as `named_only` says; `none` when there is none.
    /// Both lookups read `functions_by_name`, so the registry must be finalized.
    [[nodiscard]] builtin_id find_function(cc::string_view name,
                                           cc::span<cc::string_view const> parameters,
                                           cc::span<cc::string_view const> named_only) const;
    [[nodiscard]] bool has_function_named(cc::string_view name) const;
    /// The names some function writes in `l`, which a name of the program written there must not be.
    [[nodiscard]] cc::set<cc::string> const& names_written_in(language l) const { return written_names[u8(l)]; }

    /// The whole of `prelude/builtins.sgl`, byte for byte, in registration order.
    [[nodiscard]] cc::string prelude_text() const;
};

namespace sgl::builtins
{
/// `w.text`, in parentheses when it binds looser than `needed`.
[[nodiscard]] cc::string wrapped(written w, precedence needed);

/// `lhs op rhs`, left-associative: an equal level on the right keeps its parentheses, since `a + (b + c)` is not `a + b + c` in floats.
[[nodiscard]] written write_infix(cc::string_view op, precedence own, written lhs, written rhs);

/// `a op b` at the level `op` has in every target.
/// `op` must be one of `+ - * / % < <= > >= == !=`.
[[nodiscard]] spelling infix(cc::string_view op);

/// The names of the types the compiler itself needs: a literal's type, a condition's, a clip-space position's.
constexpr cc::string_view k_float = "float";
constexpr cc::string_view k_int = "int";
constexpr cc::string_view k_uint = "uint";
constexpr cc::string_view k_bool = "bool";
constexpr cc::string_view k_half = "half";
constexpr cc::string_view k_short = "short";
constexpr cc::string_view k_ushort = "ushort";
constexpr cc::string_view k_long = "long";
constexpr cc::string_view k_ulong = "ulong";
constexpr cc::string_view k_double = "double";
constexpr cc::string_view k_hpos4 = "hpos4";

/// Whether IEEE 754 fixes the result of `record` to the bit (EVAL-153): `+`, `-`, `*`, `/`, a negation, `sqrt`, `fma`,
/// `abs`, `floor`, `ceil`, `trunc`, `round`, `min`, `max`, `sign`, a conversion and a construction.
/// A float `%` is not, though its evaluator is exact (EVAL-83): a level below `.ieee` licenses EMIT-309's departures.
/// F1 (LEGAL-58) folds such a call of literals at every level, and LEGAL-74 reads it as a constant at `.ieee`.
[[nodiscard]] bool is_ieee_fixed(registry const& r, function_record const& record);

/// Whether `record` gives a float or a half that IEEE 754 has no operation for, so a target computes it only as precisely
/// as it states (EVAL-153): `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2`, `sinh`, `cosh`, `tanh`, `exp`, `exp2`,
/// `log`, `log2`, `pow` and `inverse_sqrt`.
/// Its evaluator computes it in f64 through soft_math and rounds once to the result's type, within a float's or a half's
/// last place of the exact value; F1 folds such a call of literals at every level, and LEGAL-74 reads it as a constant.
[[nodiscard]] bool has_stated_precision(registry const& r, function_record const& record);

/// Every builtin SGL has, registered in a fixed order and finalized.
[[nodiscard]] registry make_registry();

/// `make_registry()`, built on first use and kept for the life of the process.
/// The one cached value in the library: building it parses the whole prelude, and every compile needs it.
/// It is immutable, so it is state nobody can observe changing.
[[nodiscard]] registry const& default_registry();
} // namespace sgl::builtins
