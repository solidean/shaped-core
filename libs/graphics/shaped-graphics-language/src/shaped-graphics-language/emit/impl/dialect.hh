#pragma once

#include <clean-core/string/string.hh>
#include <clean-core/string/string_view.hh>
#include <shaped-graphics-language/emit/impl/plan.hh>

namespace sgl::emit::impl
{
/// One level of indentation in every target's text.
constexpr cc::string_view k_indent = "    ";

/// A local as its declaration needs it; every name and type is already spelled for the target.
struct local_declaration
{
    cc::string_view name;
    cc::string_view type;
    /// Empty for a local that is declared now and filled member by member afterwards.
    cc::string_view value;
    /// HLSL's array lengths, `[3][5]`, which it writes after the name; empty wherever the type says them.
    cc::string_view dimensions;
    bool is_mut = false;
    /// A local without a value that reads as a zero of its type (EMIT-311): LEGAL-68's, or one whose type holds padding
    /// fields, which HLSL's validator refuses to store undefined.
    bool is_zeroed = false;
};

/// What one target spells differently from the others.
///
/// The walk over the flat tree is `write_text`, and it is the same for every target.
/// A new target is one more dialect: its declarations, its signature, and the few answers below.
/// A dialect holds no state, so one value serves every call.
class dialect
{
public:
    /// As the header comment names the target: "HLSL for dx12".
    [[nodiscard]] virtual cc::string_view description() const = 0;

    /// Which column of a builtin's record this target reads: how a type is named and how a call is written.
    [[nodiscard]] virtual builtins::language language() const = 0;

    /// True when `name(a, b)` builds a value of a struct; false when a local must be declared and its members assigned.
    [[nodiscard]] virtual bool has_struct_constructor() const = 0;

    /// One line without indentation and without a line break: `let n: vec3f = normalize(p.normal);`.
    /// A mutable local without a value is declared and nothing else: `float x;`, and `var x: f32;`, which WGSL zeroes.
    virtual void write_local(cc::string& out, local_declaration const& local) const = 0;

    /// One line without indentation and without a line break, for a value that is evaluated and dropped: `saturate(x);`.
    /// WGSL refuses a bare call of a function whose value must be used, so there it is `_ = saturate(x);`.
    virtual void write_eval(cc::string& out, cc::string_view value) const = 0;

    /// True for a target with C's control flow: `if (c)` with the brace on a line of its own, `while (true)`, and
    /// `do { … } while (false);` for a `once`.
    /// False for WGSL: `if c {`, `loop {`, and a `once` that is `loop { … break; }`.
    [[nodiscard]] virtual bool is_c_like() const = 0;

    /// True where the target's compiler reads `#line 12 "file.sgl"` (EMIT-182).
    [[nodiscard]] virtual bool has_line_directives() const { return false; }
    /// Whether a ray query is written to see micromaps on a device that has them, by its constant flags, none where
    /// they are no constant (EMIT-184).
    [[nodiscard]] virtual bool flags_query_for_micromaps(cc::optional<u32>) const { return true; }

    /// What an emulated trace reads, for a dialect whose `write_declarations` does not write it: WGSL's does.
    virtual void write_acceleration_pool(cc::string&) const {}
    /// How a trace names acceleration member `resource` where the target traces by address; empty where it names the
    /// resource itself, as every target but vulkan's does.
    [[nodiscard]] virtual cc::string acceleration_by_address(plan const&, i32 /*resource*/) const { return {}; }
    /// The length of the buffer or `bytes` declared as `name`, in elements or bytes (CHK-460); MSL has none.
    [[nodiscard]] virtual cc::string buffer_length(cc::string_view name, bool is_bytes) const = 0;
    /// What the text declares before the entry point for `buffer_length` of `name`, empty where nothing.
    [[nodiscard]] virtual cc::string buffer_length_helper(cc::string_view, bool) const { return {}; }
    /// `buffer_length` of the element `index` of the binding array `name`; only HLSL reaches this, since WGSL has no
    /// binding arrays and MSL no lengths.
    [[nodiscard]] virtual cc::string buffer_length_at(cc::string_view, cc::string_view, bool) const { return "0u"; }
    /// Its helper, for an array of `count` elements, 0 where unbounded; `may_waterfall` where the stage has subgroup operations.
    /// `writes_around` where the device's driver needs a non-uniform element's length asked at uniform indices.
    [[nodiscard]] virtual cc::string buffer_length_at_helper(cc::string_view, bool, bool, i32, bool, bool) const
    {
        return {};
    }

    /// True where `v.zy = value;` assigns through a swizzle; WGSL assigns one component at a time (EMIT-143).
    [[nodiscard]] virtual bool assigns_through_swizzles() const { return true; }

    /// A `discard` as a whole statement: `discard;`, or MSL's `discard_fragment();` (EMIT-117).
    [[nodiscard]] virtual cc::string_view discard_statement() const { return "discard;"; }
    /// EMIT-296: whether an `if` whose one statement is a `discard` is `conditional_discard`, which the target's
    /// compiler writes as a discard of the condition with no branch; false where it stays an `if`.
    [[nodiscard]] virtual bool has_conditional_discard() const { return false; }
    /// That statement, of `condition` already wrapped for a `?:`.
    [[nodiscard]] virtual cc::string conditional_discard(cc::string_view /*condition*/) const { return {}; }

    /// True where a thread sees its own earlier store to an image only after `img.fence();`, which is MSL (EMIT-151).
    [[nodiscard]] virtual bool fences_image_stores() const { return false; }

    /// The line ahead of a loop that asks the target to keep it a loop, `[loop]`; empty where the target has none.
    [[nodiscard]] virtual cc::string_view rolled_loop_hint() const { return {}; }

    /// The head of a `for` over a range of `type`, an int's or a walk's uint (CHK-415), without the brace:
    /// `for (int i = 0; i < n; ++i)`.
    virtual void write_for_head(cc::string& out,
                                cc::string_view type,
                                cc::string_view index,
                                cc::string_view first,
                                cc::string_view end) const = 0;

    /// One constant of an enum, without indentation and with its line break: `static const int light_kind_point = 0;`.
    virtual void write_enum_constant(cc::string& out, cc::string_view name, i32 value) const = 0;
    /// One variable of workgroup memory, a line of its own: at file scope, or at the top of the function where
    /// `declares_workgroup_in_function` says so.
    virtual void write_workgroup(cc::string& out, planned_workgroup const& w, plan const& p) const = 0;
    [[nodiscard]] virtual bool declares_workgroup_in_function() const { return false; }

    /// The structs of `p.structs` and the constant block, each followed by an empty line.
    virtual void write_declarations(cc::string& out, plan const& p) const = 0;

    /// The resources of one binding, which is one group, each declared at file scope with its own address.
    /// One group: its constant blocks in slot order, the block of its plain members first, then its resources; never
    /// called for a group with neither.
    virtual void write_group(cc::string& out,
                             plan const& p,
                             cc::span<planned_constants const> blocks,
                             cc::span<planned_resource const> buffers) const = 0;

    /// One file-scope sampler, a line of its own at the address of the pipeline layout's static samplers (EMIT-133).
    /// A target that takes it as a parameter of the entry point writes nothing here.
    virtual void write_file_sampler(cc::string& out, plan const& p, planned_sampler const& s) const = 0;

    /// How the target spells a texture, an image or a sampler type, as a helper's parameter declares it.
    [[nodiscard]] virtual cc::string resource_text(plan const& p, check::type_id type) const = 0;

    /// Everything of the function up to and including the line that opens its body.
    virtual void write_function_head(cc::string& out, plan const& p) const = 0;
    /// What follows the entry point's function, such as the hull function a tessellation control stage hands its
    /// control points on through; nothing for most stages.
    virtual void write_function_tail(cc::string&, plan const&) const {}

protected:
    ~dialect() = default;
};

[[nodiscard]] dialect const& dialect_of(target t);

/// The name of a type as `d` writes it: a builtin's spelling, or the planned name of a struct of the program.
[[nodiscard]] cc::string_view type_text(plan const& p, dialect const& d, check::type_id type);
/// Each argument's type of `c` as `d` writes it, a resource's as its declaration names it.
[[nodiscard]] cc::vector<cc::string> argument_types_of(plan const& p, dialect const& d, check::flat_call const& c);

/// The constants of every enum of `p`, each set followed by an empty line; a dialect calls it from its declarations.
void write_enum_constants(cc::string& out, plan const& p, dialect const& d);
/// The helpers the entry point's builtin calls need, each once, ahead of the function.
void write_helpers(cc::string& out, plan const& p, dialect const& d);
/// Every resource of the entry point, handed to the dialect one binding at a time, and then its file-scope samplers.
void write_buffers(cc::string& out, plan const& p, dialect const& d);

/// The text of an entry point, and where each line of its function body came from.
struct written_text
{
    cc::string text;
    cc::vector<line_origin> lines;
    /// The body reads an acceleration member by its address, through `sg_acceleration_addresses` (EMIT-272).
    bool reads_acceleration_by_address = false;
};

/// The whole text of the planned entry point: a header comment, the declarations, and the function.
/// Mints what the body still needs from `p.names`.
/// The line table is empty unless `sources` names the files.
[[nodiscard]] written_text write_text(plan& p, dialect const& d, options const& sources);

// Each defined by its target's file.
[[nodiscard]] dialect const& hlsl_dx12_dialect();
[[nodiscard]] dialect const& hlsl_vulkan_dialect();
[[nodiscard]] dialect const& wgsl_dialect();
[[nodiscard]] dialect const& msl_dialect();
} // namespace sgl::emit::impl
