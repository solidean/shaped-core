#pragma once

#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/error/result.hh>
#include <clean-core/string/string.hh>
#include <clean-core/string/string_view.hh>
#include <shaped-graphics-language/check/features.hh>
#include <shaped-graphics-language/check/footprint.hh>
#include <shaped-graphics-language/check/symbols.hh>
#include <shaped-graphics-language/driver/describe.hh>
#include <shaped-graphics-language/emit/emit.hh>
#include <shaped-graphics-language/legalize/legalize.hh>

/// One entry point of one SGL source, asked for as the text of one target.
struct sgl::text_request
{
    cc::string_view source;
    /// What a diagnostic calls the source; it is never opened.
    cc::string_view source_name = "<sgl>";
    /// The files whose modules the source may `use`.
    cc::span<library_file const> library;
    /// The entry point's name as the source writes it.
    cc::string_view entry_point;
    /// The stage the caller expects the entry point to be; `none` takes whichever it is.
    check::stage stage = check::stage::none;
    emit::target target = emit::target::hlsl_dx12;
    /// The values this compile gives the source's options, by name (CHK-354); an option left out keeps its default.
    /// A used module's option is named `module.name`.
    /// A name no option has, a value of another type than the option's, and a name given twice are `invalid-option`.
    cc::span<check::option_value const> options;
    /// Runs the source's own tests after it checked, and makes a test that does not pass an error like any other.
    /// The tests run with every option at its default, whatever `options` says.
    bool run_tests = false;
    /// Writes `#line` into HLSL and MSL, so their compilers and debuggers name the SGL line (EMIT-182).
    /// The line table is written either way.
    bool line_directives = false;
    /// Writes every print and every failed assert into sg's debug buffer, and describes each site (EMIT-183).
    /// Without it the text holds neither.
    bool diagnostics = false;
    /// What the text does where an integer division by zero or an array index outside the array would run (LEGAL-65).
    /// `report` prints through the debug buffer, and so is `abort` without `diagnostics`.
    check::undefined_guard guards_undefined = check::undefined_guard::none;
    /// Writes an inline trace as its emulated form on HLSL too, reading sg's acceleration pool (EMIT-135).
    /// A package's `SOFTWARE_TRACE` asks for it, so an inline trace sees what moves wherever it runs; WGSL has no other form.
    bool software_trace = false;
    /// Compiles an entry point whose `@float` WGSL cannot keep at `fast`, with a warning, rather than refusing it (EMIT-185).
    /// The host's to give, since only the code that picked WebGPU knows whether running without the guarantee will do.
    bool weakens_float = false;
    /// The least float guarantee every entry point is compiled at, as if each stated it with `@float` (CHK-435).
    /// An entry point that reaches a stricter level keeps its own; one raised past what the target keeps is refused,
    /// naming the floor (EMIT-185), and `weakens_float` weakens it on WGSL as it does a stated level.
    check::float_level float_floor = check::float_level::fast;
    /// What the device has, each named as `sg::feature` names it, which `has` answers once inlined (CHK-426).
    /// With `float_atomic_add` an `atomic[float]` is the target's own float atomic where the target can say one,
    /// vulkan and metal, and a `uint`'s bits elsewhere.
    check::feature_set device_features;
    /// How each granted feature is written, which `emit::fills_of` offers per target (EMIT-265).
    /// A granted feature not named here is `native`, so a compile that names none writes what it always wrote.
    /// A fill of a feature `device_features` does not grant, a feature named twice, and a fill the target does not
    /// offer are each an error of the request.
    cc::span<check::feature_fill const> fills;
    /// How the core constructs are written (EMIT-265); `native` for both is the default, at Shader Model 6.8 on dx12.
    /// A host compiling dx12 for Shader Model 6.6 asks `{.draw_start = root_constant, .wave_size = none}`, and then
    /// writes the draw's start into the slot an entry point that takes it lists (EMIT-271).
    check::core_fills core;
    /// `hlsl-vulkan` written as SPIR-V by SGL itself, which `emitted_source::spirv` then holds.
    emit::native_route native = emit::native_route::text;
    /// What the native route writes of the source, for a debugger to read (EMIT-257).
    /// `none` writes the binary byte for byte as it is without the option; the text route has `line_directives`.
    emit::debug_info native_debug_info = emit::debug_info::none;
    /// A mesh or geometry entry point as one half of its polyfill (CHK-524, CHK-525), which
    /// `emitted_source::mesh_layout` then describes.
    emit::mesh_form mesh = emit::mesh_form::native;
    /// The vertex stage a geometry or tessellation control entry point's compute half runs (CHK-525, CHK-527): its
    /// pipeline's.
    cc::string_view polyfill_vertex;
    /// The tessellation control stage before a tessellation evaluation entry point whose compute half is asked for
    /// (CHK-527): its pipeline's.
    cc::string_view polyfill_control;
    /// The task stage that launches a mesh entry point whose compute half or scan is asked for (CHK-524): its
    /// pipeline's, where it has one.
    cc::string_view polyfill_task;
};

/// A feature an entry point consults and the fills a target offers for it, most demanding first (EMIT-266).
/// Not granting the feature is the axis's last value, which `fills` does not list.
struct sgl::variant_axis
{
    check::feature f = check::feature::binding_arrays;
    cc::vector<check::fill> fills;

    [[nodiscard]] bool operator==(variant_axis const& rhs) const
    {
        return f == rhs.f && ast::impl::is_equal(fills, rhs.fills);
    }
};

/// One variant a bake compiles: each granted feature with its fill, and the core constructs' fills (EMIT-266).
/// A feature absent from `fills` is not granted.
/// It is canonical: its fills stand in feature order, each feature at most once, so two keys of one variant are equal.
class sgl::variant_key
{
public:
    /// Nothing granted, and both core constructs `native`.
    variant_key() = default;
    /// The key of `fills` and `core`, its fills in feature order whatever order they came in.
    /// A feature named twice is an error, which names it.
    [[nodiscard]] static cc::result<variant_key, cc::string> of(cc::span<check::feature_fill const> fills,
                                                                check::core_fills core = {});

    /// In feature order; what `text_request::fills` takes.
    [[nodiscard]] cc::span<check::feature_fill const> fills() const { return _fills; }
    [[nodiscard]] check::core_fills core() const { return _core; }
    /// `shader_execution_reordering=nvapi;draw_start=root_constant;wave_size=none`: the granted features in feature
    /// order, then each core construct whose fill is not `native`; empty for nothing granted and both native.
    [[nodiscard]] cc::string to_string() const;
    /// What `text_request::device_features` grants for it.
    [[nodiscard]] check::feature_set granted() const;

    [[nodiscard]] bool operator==(variant_key const& rhs) const
    {
        return ast::impl::is_equal(_fills, rhs._fills) && _core == rhs._core;
    }

private:
    cc::vector<check::feature_fill> _fills;
    check::core_fills _core;
};

/// Every entry point of one SGL source, asked for as the text of each of `targets`.
struct sgl::all_text_request
{
    cc::string_view source;
    /// What a diagnostic calls the source; it is never opened.
    cc::string_view source_name = "<sgl>";
    /// The files whose modules the source may `use`.
    cc::span<library_file const> library;
    cc::span<emit::target const> targets;
    /// What the device has, for every target alike, as `text_request`'s.
    check::feature_set device_features;
    /// How it is filled, as `text_request`'s, each fill on the targets that offer it; a target that offers a fill
    /// writes its feature or construct `native` (EMIT-265).
    /// A fill none of `targets` offers is an error of the request, as `text_request`'s other errors of fills are.
    cc::span<check::feature_fill const> fills;
    check::core_fills core;
};

/// Which slot an `interface_binding` the program never declared is: one the host lays out itself.
/// A host that knows none of them refuses every one it does not know, by `is_reserved`, which keeps it safe.
enum class sgl::reserved_slot : sgl::u8
{
    /// A binding of the program, which is no reserved slot.
    none,
    /// NVAPI's shader extension slot, the counter UAV an `nvapi` fill talks to NVIDIA's driver through (EMIT-265).
    /// It is a structured buffer of `stride` bytes with a counter, which no root descriptor can be: the host covers it
    /// as a UAV in a descriptor table of its root signature, binds a null or a valid buffer there, and enables the slot
    /// on its device.
    nvapi_extension,
    /// The draw's start under the `root_constant` fill of `draw_start` (EMIT-271): a block of `block_size` bytes, the
    /// first vertex at byte 0 and the first instance at byte 4, each a `uint`, which the host writes as root constants
    /// before every direct draw of the pipeline, and whose indirect draws it refuses.
    draw_start,
    /// vulkan's `sg_acceleration_addresses` (EMIT-272): a block of `block_size` bytes, `uint4[8]`, which every trace of
    /// SGL's on vulkan reads its acceleration structure's device address from, rather than its descriptor.
    /// The host fills it before every dispatch, draw and trace that uses it, with each acceleration member's address.
    /// An acceleration binding's position k is the number of `bindings` of kind `acceleration_structure`, not reserved,
    /// ordered before it by `group` and then by `slot`; a binding array of them takes one position, whose address no
    /// trace reads.
    /// Its address is `uint4` k / 2, `.xy` for an even k and `.zw` for an odd one, each address's low word first.
    /// Positions agree across a pipeline's stages (CHK-184), so the host fills one block per pipeline, 0 where nothing
    /// is bound; 16 positions fit, and EMIT-272 says what a trace past them does.
    /// sg lays it out and fills it itself wherever a layout holds an acceleration member.
    acceleration_addresses,
};

/// One slot the text declares for the host to bind: a block of constants or a resource, with every fact its API needs.
/// Enums are spelled as the sg enum value they are, as `sgl describe` spells them; empty where a fact does not apply.
struct sgl::interface_binding
{
    /// What the host binds it by: `work.values` for a resource, the binding's own name for a block of constants.
    cc::string name;
    /// As the text spells it, which is what the target's compiler reflects.
    cc::string emitted;
    /// `constant` for a block of constants.
    described_member_kind kind = described_member_kind::constant;
    /// The `@inline` block, which takes no group and rides as inline constants.
    bool is_inline = false;
    /// A file-scope sampler, a static sampler of the pipeline layout that no group holds: `slot` is its index there.
    bool is_file_sampler = false;
    /// A slot no binding of the program declares, which the host lays out itself, at the address `group` and `slot` give;
    /// `reserved` says which.
    bool is_reserved = false;
    /// Which reserved slot it is; `none` exactly where `is_reserved` is false.
    reserved_slot reserved = reserved_slot::none;
    /// The group it is listed at, counted without the `@inline` binding, and its slot there.
    /// -1 and 0 for the `@inline` block, -1 and its index for a file-scope sampler, and a reserved slot's address on the
    /// target: the dx12 space and register, or the vulkan set and binding.
    i32 group = -1;
    i32 slot = 0;
    /// A binding array's length, taking `count` consecutive slots from `slot`; 1 for everything else.
    i32 count = 1;
    /// Whether the entry point's code reaches it; the text declares every slot of every binding it lists either way.
    bool is_used = false;
    /// A block's size in bytes, where its last constant ends; 0 for a resource.
    i32 block_size = 0;
    /// A reserved slot's structured buffer: its element's bytes, and that it has a counter; 0 and false elsewhere,
    /// where `emit::emitted_layout` places a buffer's elements.
    i32 stride = 0;
    bool has_counter = false;
    cc::string access;
    cc::string texture_dimension;
    cc::string sample_type;
    cc::string image_format;
    cc::string sampler_type;
};

/// The text of one entry point, and the name that text declares it under.
struct sgl::emitted_source
{
    cc::string text;
    /// The SPIR-V `text_request::native` asked for; empty where the text is what was written.
    cc::vector<u32> spirv;
    /// The DXIL container the same request asked for on dx12.
    cc::vector<byte> dxil;
    /// What kept a `prefer` from writing either, for a reader.
    cc::string native_gap;
    /// Where DXIL's packer places what crosses the entry point's edge, wherever a dx12 request took the native route.
    /// It stands beside `native_gap`, since a signature needs no lowering of the body.
    cc::vector<ir::dxil::signature_element> signature;
    check::stage stage = check::stage::none;
    /// The source's name, unless the target reserves it: HLSL and MSL both reserve words an SGL author may pick.
    /// A caller compiling the text asks for THIS name.
    cc::string entry_point;
    /// Every slot the text declares, in the order of the binding list and then of each binding's slots, and then the
    /// file-scope samplers its code reaches.
    /// This is the interface a host builds against; a compiler's reflection of the text can only confirm it.
    cc::vector<interface_binding> bindings;
    /// The reserved bindings the text declares, by name, in the order its code first reached them.
    /// A host binds them at their fixed addresses, and a polyfill's layout holds only these where a backend counts its
    /// buffers, as WebGPU does: a geometry stage's compute half reads `sg_geometry_vertices{i}` only for the streams its
    /// vertex stage takes members from (CHK-525).
    cc::vector<cc::string> reserved;
    /// A compute entry point's grid; `{1, 1, 1}` for every other stage.
    i32 workgroup[3] = {1, 1, 1};
    /// A bare @compute's: the compile chose `workgroup`, so the host dispatches it by threads alone (CHK-520).
    bool is_dispatched_by_threads = false;
    /// The subgroup size a compute entry point prefers, which the host asks the device for; 0 where it prefers none.
    i32 preferred_subgroup_size = 0;
    /// A pixel entry point's render targets: how many, and the `@pixel struct` it returns; -1 and empty otherwise.
    i32 color_targets = -1;
    cc::string target_struct;
    /// A vertex entry point's `@vertex struct`, named as `target_struct` is; empty for every other stage and for a vertex
    /// entry point that draws from no vertex buffer (EMIT-268).
    /// The struct's own description, the C++ type a host generates, is the declaring file's `structs`.
    cc::string vertex_input;
    /// Every attribute that struct hands the entry point, in location order, as `described_entry_point` has them: what an
    /// input layout is built from, wherever the struct is declared (EMIT-268); empty where `vertex_input` is.
    cc::vector<described_vertex_attribute> vertex_attributes;
    /// A ray-tracing stage's payload, or a callable's parameter, its structural hash as 32 hex digits, and its bytes, as
    /// `described_entry_point` has them (EMIT-269); empty and 0 for any other stage and for a stage without one.
    cc::string payload;
    cc::string payload_shape;
    i32 payload_size = 0;
    /// A procedural closest or any hit's attributes, or what an intersection reports, and its structural hash as 32 hex
    /// digits (EMIT-270); both empty for a triangle hit and for every other stage.
    cc::string attributes;
    cc::string attributes_shape;
    /// A hit's or an intersection's attributes in bytes, 8 for a triangle's barycentrics; 0 for every other stage.
    /// A host building its own ray-tracing pipeline takes the largest of its shaders' as its attribute size.
    i32 attribute_size = 0;
    /// What a device needs to run the entry point, each named as `sg::feature` names it; empty is portable.
    check::feature_set features;
    /// A `hlsl-dx12` compile's: the DXIL shader model the output needs, which a host compiles the text at (EMIT-264).
    /// It is the highest `check::dxil_shader_model_of` of each feature of `features` in its fill, and of each core
    /// construct the output wrote natively; 6.6 where none needs more.
    /// SGL's own DXIL states it.
    check::dxil_shader_model dxil_shader_model;
    /// What the host hands DXC beside the text for that model: `-enable-payload-qualifiers` where the text states a
    /// payload's access qualifiers below Shader Model 6.7 (EMIT-264).
    cc::vector<cc::string> dxc_args;
    /// The text includes `nvHLSLExtns.h`, which the host puts on DXC's include path: an `nvapi` fill wrote it (EMIT-265).
    bool needs_nvapi_header = false;
    /// Every feature the entry point consulted, each with the fills the target offers, in feature order (EMIT-266).
    /// Granted or not, so one compile tells a bake every variant there is.
    cc::vector<variant_axis> axes;
    /// The float guarantee the text keeps (CHK-435, EMIT-185): the entry point's, or `fast` where it was weakened.
    check::float_level float_guarantee = check::float_level::fast;
    /// The function that raised the entry point's guarantee, by name; empty at `fast`, and where the floor raised it.
    cc::string float_raised_by;
    /// `text_request::float_floor` raised the guarantee past every level the entry point reaches (CHK-435).
    bool is_float_raised_by_floor = false;
    /// LEGAL-69: the bytes of workgroup memory the profile could not shadow, whose reads it tests not; 0 where it did.
    i32 unshadowed_bytes = 0;
    /// The options the entry point reaches, by name, in declaration order (CHK-355).
    cc::vector<cc::string> options;
    /// What the entry point's code does to each binding it lists, keyed by host name; a slot it never touches is absent.
    cc::vector<check::slot_footprint> footprint;
    /// Every constant block and buffer element as the text declares it, which a compiler reflecting the text reports.
    cc::vector<emit::emitted_layout> layouts;
    /// Where each line of the function body came from, in text order (EMIT-181).
    cc::vector<emit::line_origin> lines;
    /// What each file a `line_origin` names is called, by its position.
    cc::vector<cc::string> line_files;
    /// Every print and assert the text writes into sg's debug buffer; empty without `text_request::diagnostics`.
    cc::vector<emit::debug_site> debug_sites;
    /// The slots a polyfilled mesh or geometry entry point's halves agree on (CHK-524, CHK-525); empty unless
    /// `text_request::mesh` asked.
    cc::optional<check::mesh_polyfill_layout> mesh_layout;
    /// The records a polyfilled task stage's forms agree on (CHK-524): the task entry point's compute form, and a mesh
    /// entry point's compute half and scan where `text_request::polyfill_task` named the task; empty otherwise.
    cc::optional<check::task_polyfill_layout> task_layout;
    /// What a polyfilled tessellation's forms agree on (CHK-527): the control stage's compute half, and the evaluation
    /// stage's compute and vertex halves; empty otherwise.
    cc::optional<check::tessellation_polyfill_layout> tessellation_layout;
    /// The names of the library files the source reached through `use`, which an edit of any of them changes the text of.
    cc::vector<cc::string> library_files;
    /// The modules those files are of, and the source's own where it has a `module` line: a file that joins one of them
    /// changes the text too.
    cc::vector<cc::string> modules;
    /// One entry per warning, `cube.sgl:12:5: warning: no-effect: ...` and its notes on the lines under it.
    /// Each is written as an error is, but with no line end after its last line.
    /// They are the source's and its library files', and those judged of this entry point's inlined body (CHK-402).
    cc::vector<cc::string> warnings;
};

/// One entry point on one target, as `compile_all_to_text` wrote it or said why it could not.
struct sgl::entry_text
{
    cc::string entry_point;
    emit::target target = emit::target::hlsl_dx12;
    cc::result<emitted_source, cc::string> text;
};

namespace sgl
{
/// The whole pipeline in one call: parse, build the AST, check against the embedded prelude, and emit one entry point.
///
/// Total: every failure is the error of the result, as text that is meant to be read.
/// A diagnostic is one line, `cube.sgl:12:5: error: unknown-name: foo`, and an error of any phase means there is no text.
/// An error judged of another entry point's inlined body is that one's alone, and fails only its compile (CHK-402).
/// Only the entry points the request names are built, every ray-tracing stage where one is, so a sibling's warnings
/// never reach this compile; `compile_all_to_text` writes each entry point the same text.
/// An entry point the source does not hold, and one whose stage is not `request.stage`, are errors that name what the source does hold.
/// Warnings alone do not fail, and come back as the text's `warnings`; a failure's error holds the errors alone.
///
/// Deterministic, and it reads nothing but its arguments, so the text may be cached under the source and the request.
/// A cache that outlives the process keys on `compiler_fingerprint()` too.
[[nodiscard]] cc::result<emitted_source, cc::string> compile_to_text(text_request const& request);

/// A hash of this build's compiler sources and embedded prelude, generated by the build.
/// It changes with any edit to them, so a persistent cache keyed on it never serves another compiler's text.
[[nodiscard]] cc::string_view compiler_fingerprint();

/// Every entry point of one source on every target asked for, from one pass of the front end.
/// A call of `compile_to_text` per entry point and target checks the source, prelude included, that many times.
/// An error of the front end is the error of the result; an entry point one target cannot write is that element's error.
/// Ordered by entry point as the source declares them, then by target as asked.
[[nodiscard]] cc::result<cc::vector<entry_text>, cc::string> compile_all_to_text(all_text_request const& request);
} // namespace sgl
