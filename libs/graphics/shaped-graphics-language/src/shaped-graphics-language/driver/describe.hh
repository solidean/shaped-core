#pragma once

#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/error/optional.hh>
#include <clean-core/error/result.hh>
#include <clean-core/string/string.hh>
#include <clean-core/string/string_view.hh>
#include <shaped-graphics-language/check/footprint.hh>
#include <shaped-graphics-language/check/symbols.hh>
#include <shaped-graphics-language/driver/library_file.hh>

/// What the host side of one SGL source is generated from: its binding groups, its pipeline-edge structs and its entry points.
///
/// This is the seam between the compiler and a build that writes C++, and it knows nothing about that C++.
/// A type is named as SGL spells it, `float3` or `mat4`, and mapping it to a host type is the reader's job.
/// It holds only what the file itself declares: a module it `use`s describes its own declarations.
/// The callable section is the exception: it lists the tables of every module the program reaches, since their places
/// are the program's (CHK-562).
/// A name of such a module the file writes is spelled as the program names it, `view.frame`, whatever name the file's
/// `use` gave the module, so the host refers to that module's declaration rather than generating a second one.
///
/// **Every struct name in the description is the struct's host name**: `m.name` for another module's struct (CHK-348),
/// bare for the described source's own, and an instance of a generic struct as the target text names it,
/// `pair_float_int` (EMIT-179), qualified by its template's module.
/// That holds wherever a struct is named: an entry point's vertex input, payload and attributes, a pipeline's vertex input
/// and target set and its frozen lines, a ray set's payloads, a callables table's parameter, a memory struct and a
/// member's type, an array of a struct as its element with its lengths, `view.light[4]`.
/// So two structs of one bare name, the source's own and a module's, are never named alike.

/// What a binding member is to the host.
enum class sgl::described_member_kind : sgl::u8
{
    /// A plain value in a block: the `@inline` one, or the constant buffer a group owns; at an offset every target agrees on.
    constant,
    /// A `buffer[T]`, which the host binds as a resource of its own.
    buffer,
    /// `bytes` or `mut bytes`: raw memory the host binds as a byte-addressed view of a buffer.
    bytes,
    /// A sampled texture, `texture_2d[float4]` or a depth texture.
    texture,
    /// A storage texture, `out image_2d[.rgba8_unorm]`.
    image,
    /// A sampler: one the host binds, or a static one of the group, which carries `sampler_state`.
    sampler,
    /// `acceleration_structure[.geometry]`: the TLAS a trace runs against, which the host binds as a `tlas_view`.
    acceleration_structure,
    /// `constants[T]`: a constant buffer of its own, at its own slot, which the host binds as a view of `T` (CHK-539).
    constants_buffer,
};

/// A static sampler's settings, named as `sg::sampler`'s fields and enum values name them.
struct sgl::described_sampler
{
    cc::string min_filter;
    cc::string mag_filter;
    cc::string mip_filter;
    cc::string address_u;
    cc::string address_v;
    cc::string address_w;
    /// Empty for a sampler that compares nothing.
    cc::string compare;
    i32 max_anisotropy = 1;
    f32 min_lod = 0.0f;
    f32 max_lod = 0.0f;
    f32 mip_lod_bias = 0.0f;
};

/// A file-scope `sampler name:`, a static sampler of the pipeline layout of every entry point that uses it.
struct sgl::described_file_sampler
{
    cc::string name;
    /// Its index in every pipeline layout (EMIT-133): its position among the samplers of the modules the program reaches,
    /// those of each module after those of the modules it uses.
    i32 index = 0;
    /// Its `sg::sampler_binding_type`: `filtering`, `non_filtering` or `comparison`.
    cc::string sampler_type;
    described_sampler settings;
    /// The settings' structural hash (`check::structural_hash`), as 32 hex digits: what a hot reload compares.
    cc::string shape;
};

struct sgl::described_binding_member
{
    cc::string name;
    described_member_kind kind = described_member_kind::constant;
    /// A constant's type, a buffer's element, a `constants[T]`'s `T`, and any other resource's whole spelling:
    /// `out image_2d[.rgba8_unorm]`.
    cc::string type;
    /// A constant's byte offset in its block; -1 for a resource.
    i32 offset = -1;
    /// A constant's size in bytes, and the bytes a `constants[T]` reads of its buffer; 0 for any other resource.
    i32 size = 0;
    /// A resource's position among its binding's resources; -1 for a constant.
    /// A binding array takes `count` consecutive slots from this one.
    i32 slot = -1;
    /// A binding array's length; 1 for any other resource and for a constant.
    i32 count = 1;
    /// A buffer's bytes per element, by the storage rule; 0 for every other kind.
    i32 stride = 0;
    /// What the host binds a resource by, `binding.member`; empty for a constant.
    /// slib renames the compiled shader's reflected binding to it, so it is the name sg sees.
    cc::string host_name;

    // What an `sg::binding` states beyond its kind, each spelled as the sg enum value it is; empty where it does not apply.
    /// A texture's or an image's `sg::texture_view_dimension`: `tex_2d`.
    cc::string texture_dimension;
    /// A texture's `sg::texture_sample_type`: `filterable_float`, `depth`, ….
    cc::string sample_type;
    /// An image's `sg::pixel_format`: `rgba8_unorm`.
    cc::string image_format;
    /// The option an image's format names, whose value `image_format` is described with; empty for a literal format.
    cc::string format_option;
    /// The option a binding array's length names, whose value `count` is described with; empty for a literal length.
    cc::string count_option;
    /// Every resource's `sg::access_mode`: `read`, `write` or `read_write`.
    cc::string access;
    /// A sampler's `sg::sampler_binding_type`: `filtering`, `non_filtering` or `comparison`.
    cc::string sampler_type;
    /// A static sampler of the group; absent for one the host binds.
    cc::optional<described_sampler> static_sampler;
};

struct sgl::described_binding
{
    cc::string name;
    /// `@inline`: every member is a constant, and the block rides as inline constants rather than as a group.
    bool is_inline = false;
    cc::vector<described_binding_member> members;
    /// Where the last constant ends; 0 without one.
    i32 block_size = 0;
    /// A group's constant block: its slot, which is 0, and the name the host binds it by, which is the binding's own,
    /// `view.frame` for a module's (CHK-171).
    /// An `@inline` binding's block takes no slot, -1, and is named so too; a group without a plain member is -1 and empty.
    i32 block_slot = -1;
    cc::string block_host_name;
    /// The binding's structural hash (`check::structural_hash`), its members and its layout rule, as 32 hex digits:
    /// what a hot reload compares.
    cc::string shape;
    /// The options its members' types name, an image's format or an array's length, by name in declaration order.
    /// Its layout and its formats are then those of the values this describe was given.
    cc::vector<cc::string> options;
};

struct sgl::described_struct_member
{
    cc::string name;
    cc::string type;
    /// Vertex attribute i of a `@vertex struct`, render target i of a `@pixel struct`.
    i32 location = -1;
    /// The buffer a vertex input member is read from, and whether it steps per instance; empty on a `@pixel struct`.
    cc::string stream;
    /// A vertex input member's `sg::vertex_attribute_format` where `@format` states one; empty for its type's own.
    cc::string format;
    /// A `@pixel struct` member that is no color target: "depth" or "sample_mask"; empty for a color target.
    cc::string output;
    /// A vertex input member's dx12 semantic, which its input layout names it by (EMIT-28); empty on a `@pixel struct`.
    cc::string semantic;
    bool is_per_instance = false;
    /// A vertex input's matrix or array, which takes `pieces` attributes of type `piece` from `location` on: its columns or
    /// its elements, each at its member's semantic and its own index (EMIT-174); 0 for any other member.
    i32 pieces = 0;
    cc::string piece;
};

/// One attribute of the vertex input an entry point reads, as its input layout names it (EMIT-268).
/// A matrix or array member is one per piece, its columns or its elements, each at the member's semantic and its own
/// index and at the member's location plus that index (EMIT-174).
struct sgl::described_vertex_attribute
{
    /// The member's own name, bare, as `described_struct_member::name` has it; a piece's too.
    cc::string name;
    /// Its type as SGL spells it, a piece's for a matrix or array member: `float3` for a column of a `mat3`.
    cc::string type;
    /// Its dx12 semantic (EMIT-28), and its index there: 0 for a member, the piece's position for a piece.
    cc::string semantic;
    i32 semantic_index = 0;
    i32 location = 0;
    /// Its `sg::vertex_attribute_format` where `@format` states one; empty for its type's own.
    cc::string format;
    /// The buffer it is read from (EMIT-92): its `@stream`, else `per_instance` or `per_vertex`; never empty.
    cc::string stream;
    bool is_per_instance = false;
};

/// A `@vertex struct` or a `@pixel struct`.
struct sgl::described_struct
{
    cc::string name;
    /// `vertex` or `pixel`.
    check::stage edge = check::stage::none;
    cc::vector<described_struct_member> members;
    /// The members' structural hash (`check::structural_hash`), as 32 hex digits: what a hot reload compares.
    cc::string shape;
};

/// One field of a struct in GPU memory, where the struct's address space places it.
struct sgl::described_memory_member
{
    cc::string name;
    /// A struct's by its host name, `view.light` for a module's.
    cc::string type;
    i32 offset = 0;
    i32 size = 0;
};

/// One case of a struct with cases that stands in GPU memory (CHK-540), as a host tests and builds a value of it.
struct sgl::described_case
{
    cc::string name;
    /// The case it stands in; empty at the top.
    cc::string parent;
    /// Its position among the leaves, -1 for a case that holds cases.
    i32 leaf = -1;
    /// Whether a value is in it, as a C expression over the struct's members and its variant fields' accessors; empty
    /// where nothing in the value says so.
    cc::string condition;
    /// Whether a constructor builds a value of it: a leaf whose every `@when` on its path is a conjunction of equalities.
    bool is_buildable = false;
    /// The members its constructor writes rather than takes, the tag among them, each with the C constant it writes.
    cc::vector<cc::pair<cc::string, cc::string>> writes;
};

/// A field some cases of a struct hold (CHK-543): the words of the variant region it is the bits of.
struct sgl::described_variant_field
{
    cc::string name;
    cc::string type;
    /// Where its first word is, and how many bytes its words take.
    i32 offset = 0;
    i32 size = 0;
    /// The leaves that hold it.
    cc::vector<cc::string> cases;
    /// The case that declares it; empty for one `@cases` shares.
    cc::string declared_in;
    /// Whether a `@when` reads it, so nothing but a constructor writes it.
    bool is_discriminant = false;
    /// For a field of a struct or an array, which its words hold packed: each scalar's path within the host value,
    /// `.center[1]`, and its bytes, in word order; empty for a scalar or a vector, whose host value is its words, and for
    /// a value no host type holds leaf by leaf.
    cc::vector<cc::pair<cc::string, i32>> leaves;
};

/// A struct that stands in GPU memory, placed by the rule of the one address space it is in (the spec's layout rules).
/// A struct in both a constant block and a storage buffer is `layout-conflict`, so each has exactly one layout.
struct sgl::described_memory_struct
{
    /// Its host name: `view.light` for another module's, which `module` then names too.
    cc::string name;
    /// The module it is declared in where that is not the described source's own, so the host names that module's
    /// type rather than generating one; empty otherwise.
    cc::string module;
    /// `constants` or `storage`.
    cc::string space;
    /// Where the last member ends; a buffer of it strides by this.
    i32 size = 0;
    /// Without a void member, which takes no room.
    cc::vector<described_memory_member> members;
    /// A struct with cases (CHK-540): its cases, each before those it holds, and its variant fields; empty otherwise.
    cc::vector<described_case> cases;
    cc::vector<described_variant_field> variant_fields;
};

struct sgl::described_entry_point
{
    cc::string name;
    check::stage stage = check::stage::none;
    /// A compute entry point's grid; `{1, 1, 1}` for every other stage.
    i32 workgroup[3] = {1, 1, 1};
    /// A bare @compute's: the compile chose `workgroup`, so the host dispatches it by threads alone (CHK-520).
    bool is_dispatched_by_threads = false;
    /// The subgroup size a compute entry point prefers (CHK-371); 0 where it prefers none.
    i32 preferred_subgroup_size = 0;
    /// The strictest `@float` it reaches (CHK-435), and the function that stated it, by name; empty at `fast`.
    /// Where `describe_request::float_floor` is stricter, it is the floor, no function is named, and
    /// `is_float_raised_by_floor` says so.
    check::float_level float_guarantee = check::float_level::fast;
    cc::string float_raised_by;
    bool is_float_raised_by_floor = false;
    /// The binding list in the order written, which is the order of the pipeline layout's groups with any `@inline` one last.
    /// A `@workgroup` binding is left out, since the host binds nothing for it.
    /// A binding of another module is `m.name`, whatever name the file's `use` gave the module.
    cc::vector<cc::string> bindings;
    /// The `sg::feature`s a device needs to run it, by name, in the enum's order.
    cc::vector<cc::string> features;
    /// What its code does to each binding it lists, a slot it never touches left out (the spec's bindings file, "Footprint").
    cc::vector<check::slot_footprint> footprint;
    /// The file-scope samplers its code reaches, which its pipeline layout carries, in index order.
    cc::vector<cc::string> samplers;
    /// The callables tables its code calls, `m.name` for another module's, in the order of the callable section
    /// (CHK-562): what a link numbers for it beside its samplers (LINK-3).
    cc::vector<cc::string> callables_tables;
    /// The ray set it traces, `m.name` for another module's; empty for one that traces none (LINK-8).
    cc::string ray_set;
    /// A vertex entry point's `@vertex struct`, which `structs` describes; `m.name` for another module's (EMIT-268).
    /// Empty for every other stage and for a vertex entry point that draws from no vertex buffer.
    cc::string vertex_input;
    /// Every attribute that struct hands the entry point, in location order, wherever the struct is declared (EMIT-268).
    /// Empty where `vertex_input` is.
    cc::vector<described_vertex_attribute> vertex_attributes;
    /// A ray-tracing stage's payload, or a callable's parameter, by its host name, its structural hash as 32 hex digits,
    /// and its bytes (EMIT-269).
    /// Empty and 0 for any other stage and for a stage without one.
    cc::string payload;
    cc::string payload_shape;
    i32 payload_size = 0;
    /// A procedural closest or any hit's attributes, or what an intersection reports, by its host name, and its
    /// structural hash as 32 hex digits (EMIT-270); both empty for a triangle hit and for every other stage.
    cc::string attributes;
    cc::string attributes_shape;
    /// A hit's or an intersection's attributes in bytes, 8 for a triangle's barycentrics; 0 for every other stage.
    i32 attribute_size = 0;
    /// The options it reaches, by name in declaration order (CHK-355): each distinct set of their values is one compile.
    cc::vector<cc::string> options;
};

/// One field of a pipeline's description, as the check pass resolved it.
struct sgl::described_pipeline_setting
{
    /// From the description down, with a target's member name where sg has an index: `color_targets.albedo.format`.
    cc::string path;
    check::setting_kind kind = check::setting_kind::boolean;
    /// 0 or 1 for a boolean, the value of an integer.
    i64 integer = 0;
    f64 real = 0;
    /// A case of `enum_name`, the enum of the same name in sg.
    cc::string enum_case;
    cc::string enum_name;
};

/// A `pipeline` declaration: its stages, its layout, and its settings over sg's defaults.
struct sgl::described_pipeline
{
    cc::string name;
    /// Entry point names; `pixel` is empty for a pipeline that writes depth alone.
    cc::string vertex;
    cc::string pixel;
    /// Empty for a pipeline without the stage; the two tessellation stages are both empty or neither.
    cc::string geometry;
    /// The corners of what `geometry` appends: 1 points, 2 lines, 3 triangles; 0 without a geometry stage.
    i32 geometry_corners = 0;
    cc::string tessellation_control;
    cc::string tessellation_evaluation;
    /// The mesh stage, in the vertex stage's place, which is then empty (CHK-483).
    cc::string mesh;
    cc::string task;
    /// The binding layout, in group order, and its one `@inline` binding or empty.
    cc::vector<cc::string> layout;
    cc::string inline_constants;
    /// The `@vertex struct` it reads and the `@pixel struct` it writes; `target_set` is empty without a pixel stage.
    cc::string vertex_input;
    cc::string target_set;
    /// The members of `target_set`, in location order.
    cc::vector<cc::string> targets;
    /// What its stages need of a device together, as `described_entry_point::features`.
    cc::vector<cc::string> features;
    /// The file-scope samplers any of its stages reaches, in index order.
    cc::vector<cc::string> samplers;
    /// In the order they apply, each over the ones before it.
    cc::vector<described_pipeline_setting> settings;
    /// The paths the host states at acquire, whose last setting is `.host`, in the order first set so.
    cc::vector<cc::string> open;
    /// The options any of its stages reaches, by name in declaration order.
    cc::vector<cc::string> options;
    /// What the host's generated code is built against, one `key = value` line each, in a fixed order:
    /// the layout, the inline constants, the vertex input and the target set, each as `name@shape`, and the samplers.
    /// Then the stages by name, then `features`, then the last setting of every format and of the sample count.
    /// A build bakes these, and a hot reload that finds any of them changed keeps what it had.
    cc::vector<cc::string> frozen;
};

/// A `rays` declaration: a ray-tracing pipeline's ray types, in table order.
struct sgl::described_ray_set
{
    cc::string name;
    /// Each ray type's name, and the struct its payload is, by its host name.
    cc::vector<cc::string> rays;
    cc::vector<cc::string> payloads;
    /// Parallel to `payloads`: the bytes each takes in a trace's payload, and its structural hash as 32 hex digits.
    cc::vector<i32> payload_sizes;
    cc::vector<cc::string> payload_shapes;
};

/// A `hit_group`: one row of a ray-tracing pipeline's table, a record per ray type of its set.
struct sgl::described_hit_group
{
    cc::string name;
    cc::string ray_set;
    bool is_procedural = false;
    /// Empty for a triangle group.
    cc::string intersection;
    /// Per ray type, in the set's order; empty where the record has none.
    cc::vector<cc::string> closest_hits;
    cc::vector<cc::string> any_hits;
    /// Per ray type, a procedural group's traversal function on metal: its intersection and the record's any hit as
    /// one entry point; empty for a triangle group (CHK-345).
    cc::vector<cc::string> traversals;
};

/// A `callables` table of the program's callable section: callable shaders of one parameter type (CHK-343, CHK-562).
struct sgl::described_callables
{
    /// Bare for the program's own module's, `m.name` for a module's it uses (CHK-348).
    cc::string name;
    /// The parameter's type, a struct by its host name.
    cc::string parameter;
    /// The parameter's structural hash, as 32 hex digits.
    cc::string parameter_shape;
    /// Named as `name` is.
    cc::vector<cc::string> entries;
    /// Whether the host appends callables of its own after every listed one of the section.
    bool has_host = false;
    /// Where the table starts in the callable section of every ray-tracing pipeline of the program: how many callables
    /// the tables before it hold, so `table[i]` is the section's callable `offset + i`.
    i32 offset = 0;
};

/// A `@raytracing pipeline`: its ray set, its shaders, and what sg's description needs that SGL derives.
struct sgl::described_raytracing_pipeline
{
    cc::string name;
    cc::string ray_set;
    cc::string raygen;
    /// Per ray type, in the set's order; empty for a ray type without a miss.
    cc::vector<cc::string> misses;
    /// The listed hit groups, in table order; the host's follow them where `has_host_hit_groups`.
    cc::vector<cc::string> hit_groups;
    bool has_host_hit_groups = false;
    i32 max_recursion_depth = 1;
    /// In bytes: the largest payload of its set, and the largest attributes a hit reports.
    i32 max_payload_size = 0;
    i32 max_attribute_size = 0;
    /// The binding layout, in group order, and its one `@inline` binding or empty.
    cc::vector<cc::string> layout;
    cc::string inline_constants;
    cc::vector<cc::string> features;
    /// Every callable of the program's callable section, in its order (CHK-562), which the pipeline's callable section
    /// holds first; a module's named `m.name`, as `described_callables::entries` names it (CHK-348).
    cc::vector<cc::string> callables;
    bool has_host_callables = false;
    /// The parameter a host's callable takes, a struct by its host name, and its structural hash; both empty without
    /// `.host` callables.
    cc::string host_callable_parameter;
    cc::string host_callable_shape;
    /// The file-scope samplers any of its shaders reaches, its callables included, in index order.
    cc::vector<cc::string> samplers;
    /// The options any of its shaders reaches, by name in declaration order.
    cc::vector<cc::string> options;
    /// What the host's generated code is built against, one `key = value` line each, in a fixed order:
    /// the ray set with each payload's shape and size, the raygen, the misses, the hit groups and each group's records,
    /// the callables, the recursion depth, the payload and attribute sizes, the layout, the samplers and the features.
    /// A build bakes these, and a hot reload that finds any of them changed keeps what it had.
    cc::vector<cc::string> frozen;
};

/// An `@option const` the file can set: a value the host sets for each compile (CHK-353).
struct sgl::described_option
{
    /// What a compile sets it by: its own name for the file's module, `module.name` for a module the file uses (CHK-354).
    cc::string name;
    /// `bool`, `int`, or the name of its enum, `pixel_format` for an image's format.
    cc::string type;
    /// What this describe compiled it as, spelled as a compile's value is: `8`, `-3`, `0.5`, `true`, `.rgba16_float`.
    /// Its written default, unless the request gave it another.
    cc::string value;
    /// The options its default is computed from, by the name a compile sets each by (CHK-519).
    /// A compile that gives it no value computes it from theirs, so a host leaves it unset to have it follow them.
    cc::vector<cc::string> follows;
};

/// An entry point of the source that is never built, and why: one that expects a diagnostic is judged by it (CHK-403).
/// A host builds nothing from it; it is described so a request naming it is told why, rather than that it is missing.
struct sgl::described_unbuilt_entry_point
{
    cc::string name;
    /// The stage its attribute names.
    check::stage stage = check::stage::none;
    /// For a reader: `expects a diagnostic, so it is never built`.
    cc::string why;
};

struct sgl::module_description
{
    /// The file's own and those of the modules it uses, in declaration order, a module's file ahead of the source.
    cc::vector<described_option> options;
    /// In source order.
    cc::vector<described_binding> bindings;
    cc::vector<described_struct> structs;
    /// Every struct a binding places in GPU memory, each after every struct it holds.
    cc::vector<described_memory_struct> memory_structs;
    cc::vector<described_entry_point> entry_points;
    /// The source's entry points that are never built, in source order; none of them is in `entry_points`.
    cc::vector<described_unbuilt_entry_point> unbuilt_entry_points;
    cc::vector<described_pipeline> pipelines;
    cc::vector<described_ray_set> ray_sets;
    cc::vector<described_hit_group> hit_groups;
    cc::vector<described_raytracing_pipeline> raytracing_pipelines;
    /// The program's callable section, its own tables and those of the modules it reaches, in the section's order;
    /// empty where a module itself is described.
    cc::vector<described_callables> callables;
    /// The file-scope samplers, in index order.
    cc::vector<described_file_sampler> samplers;
};

struct sgl::describe_request
{
    cc::string_view source;
    /// What a diagnostic calls the source; it is never opened.
    cc::string_view source_name = "<sgl>";
    /// The values the source's options are described with, as `text_request::options` gives them; empty for the defaults.
    cc::span<check::option_value const> options;
    /// The files whose modules the source may `use`.
    cc::span<library_file const> library;
    /// Where not empty, the module of `library` to describe instead of `source`, which is then not read: every
    /// binding and edge struct of the module's files, and the structs those bindings place.
    /// Its entry points, pipelines and ray sets are left out, since an entry point is built from the file it stands in.
    cc::string_view module;
    /// The least float guarantee every entry point is described at, as `text_request::float_floor` compiles it (CHK-435).
    check::float_level float_floor = check::float_level::fast;
};

namespace sgl
{
/// Everything the host side of `request.source` is generated from, or why it cannot be.
///
/// It holds exactly what compiles: a declaration an emitter would refuse is refused here too, in the words `compile_to_text` uses.
/// That covers every binding and every edge struct the file declares, listed by an entry point or not, and every entry point.
/// So a source that describes also emits, and a generated C++ type never stands for a shader that cannot be built.
///
/// Deterministic, and it reads nothing but its arguments.
[[nodiscard]] cc::result<module_description, cc::string> describe(describe_request const& request);
} // namespace sgl
