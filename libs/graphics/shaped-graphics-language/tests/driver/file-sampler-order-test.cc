#include "../check/check-test-support.hh"

#include <shaped-graphics-language/driver/compile_to_text.hh>
#include <shaped-graphics-language/driver/describe.hh>
#include <shaped-graphics-language/driver/link.hh>

using namespace sgl_test;

// EMIT-133: a file-scope sampler's index is its place among the samplers of the modules the program reaches, those of
// each module after those of the modules it uses, of modules that may come in either order the first by name, and the
// program's own last: the callable section's order (CHK-562).
// A module the program does not reach, the library's file order and how the program is checked must leave every index
// where it is, since a host keys what it built by the files the program reaches.

namespace
{
constexpr cc::string_view k_alpha = "module alpha\nsampler soft:\n    filter = .linear\n";
// `zeta` uses `under`, so `under`'s sampler comes before `zeta`'s although its name sorts after `alpha`'s
constexpr cc::string_view k_zeta = "module zeta\nuse under\nsampler sharp:\n    filter = .nearest\n";
constexpr cc::string_view k_under = "module under\nsampler clamped:\n    filter = .linear\n";
// reached by nothing the program uses, and using `zeta`, which the library chain once put ahead for it
constexpr cc::string_view k_aside = "module aside\nuse zeta\nfun nothing() -> float:\n    return 0.0\n";
// an option puts a module late in the library chain
constexpr cc::string_view k_alpha_with_option
    = "module alpha\n@option const strength = 1\nsampler soft:\n    filter = .linear\n";

constexpr cc::string_view k_program = R"(use zeta
use alpha
use under
sampler own:
    filter = .nearest
binding set:
    src: texture_2d[float4]
    dst: out image_2d[.rgba8_unorm]
@compute(8, 8) fun cs(@thread_id id: int3){set}:
    let uv = float2(0.5, 0.5)
    let a = set.src.sample(uv, alpha.soft, level = 0.0)
    let b = set.src.sample(uv, zeta.sharp, level = 0.0)
    let c = set.src.sample(uv, under.clamped, level = 0.0)
    let d = set.src.sample(uv, own, level = 0.0)
    set.dst.store(int2(id.x, id.y), a + b + c + d)
)";

/// The order the program wants: alpha's, then under's before zeta's, then its own.
constexpr auto k_order = cc::string_view("alpha.soft#0, under.clamped#1, zeta.sharp#2, own#3");

/// What `describe` says of the program's samplers, as `name#index` in its list's order.
cc::string described(cc::span<sgl::library_file const> library, cc::string_view program = k_program)
{
    auto const r = sgl::describe({.source = program, .source_name = "program.sgl", .library = library});
    if (r.has_error())
        FAIL(r.error());
    auto result = cc::string();
    for (auto const& s : r.value().samplers)
        result.appendf("{}{}#{}", result.empty() ? "" : ", ", s.name, s.index);
    return result;
}

/// The slots `cs`'s text binds its samplers at, as `name#slot` in the order of its bindings.
cc::string compiled(cc::span<sgl::library_file const> library, cc::string_view program = k_program)
{
    auto const r = sgl::compile_to_text({.source = program,
                                         .source_name = "program.sgl",
                                         .library = library,
                                         .entry_point = "cs",
                                         .target = sgl::emit::target::hlsl_dx12});
    if (r.has_error())
        FAIL(r.error());
    auto result = cc::string();
    for (auto const& b : r.value().bindings)
        if (b.is_file_sampler)
            result.appendf("{}{}#{}", result.empty() ? "" : ", ", b.name, b.slot);
    return result;
}
} // namespace

TEST("sgl file samplers - a module's samplers follow those of the modules it uses, and the program's come last")
{
    sgl::library_file const library[] = {{.name = "alpha.sgl", .source = k_alpha},
                                         {.name = "under.sgl", .source = k_under},
                                         {.name = "zeta.sgl", .source = k_zeta}};
    CHECK(described(library) == k_order);
    CHECK(compiled(library) == k_order);
}

TEST("sgl file samplers - a module the program does not reach moves no index, though it uses one the program does")
{
    // `aside` uses `zeta`, so in the library's chain more modules reach `zeta` than `alpha`
    sgl::library_file const library[] = {{.name = "aside.sgl", .source = k_aside},
                                         {.name = "alpha.sgl", .source = k_alpha},
                                         {.name = "under.sgl", .source = k_under},
                                         {.name = "zeta.sgl", .source = k_zeta}};
    CHECK(described(library) == k_order);
    CHECK(compiled(library) == k_order);
}

TEST("sgl file samplers - the library's file order, the `use` lines' and a module's option move no index")
{
    sgl::library_file const shuffled[] = {{.name = "zeta.sgl", .source = k_zeta},
                                          {.name = "aside.sgl", .source = k_aside},
                                          {.name = "under.sgl", .source = k_under},
                                          {.name = "alpha.sgl", .source = k_alpha}};
    CHECK(described(shuffled) == k_order);
    CHECK(compiled(shuffled) == k_order);

    auto swapped = cc::string(k_program);
    CHECK(swapped.replace_all("use zeta\nuse alpha\n", "use alpha\nuse zeta\n") == 1);
    CHECK(described(shuffled, swapped) == k_order);
    CHECK(compiled(shuffled, swapped) == k_order);

    sgl::library_file const with_option[] = {{.name = "alpha.sgl", .source = k_alpha_with_option},
                                             {.name = "aside.sgl", .source = k_aside},
                                             {.name = "under.sgl", .source = k_under},
                                             {.name = "zeta.sgl", .source = k_zeta}};
    CHECK(described(with_option) == k_order);
    CHECK(compiled(with_option) == k_order);
}

TEST("sgl file samplers - a library whose chain cannot be made checks the reached modules alone, to the same indices")
{
    sgl::library_file const broken[] = {{.name = "alpha.sgl", .source = k_alpha},
                                        {.name = "broken.sgl", .source = "module broken\nfun (\n"},
                                        {.name = "under.sgl", .source = k_under},
                                        {.name = "zeta.sgl", .source = k_zeta}};
    CHECK(described(broken) == k_order);
    CHECK(compiled(broken) == k_order);
}

namespace
{
/// Parsed library files, which a check takes by reference.
struct parsed_sources
{
    cc::vector<cc::unique_ptr<sgl::parsed_file>> parsed;
    cc::vector<cc::unique_ptr<sgl::ast::file_ast>> built;
    cc::vector<sgl::check::module_file> files;

    sgl::check::module_file add(cc::string_view source)
    {
        parsed.push_back(cc::make_unique<sgl::parsed_file>(sgl::parse(source)));
        built.push_back(cc::make_unique<sgl::ast::file_ast>(sgl::ast::build(*parsed.back())));
        files.push_back({.file = *parsed.back(), .ast = *built.back()});
        return files.back();
    }
};

/// `m.file_samplers` as `name#index`.
cc::string placed(sgl::check::checked_module const& m)
{
    auto result = cc::string();
    for (auto i = isize(0); i < m.file_samplers.size(); ++i)
        result.appendf("{}{}#{}", result.empty() ? "" : ", ", m.qualified_name_of(m.file_samplers[i]), i);
    return result;
}
} // namespace

TEST("sgl file samplers - every way of checking the program places the same samplers")
{
    auto const* const checked = sgl::checked_prelude();
    REQUIRE(checked != nullptr);
    auto sources = parsed_sources();
    // `alpha` has an option, so the whole library's chain places it late; `aside` is reached by nothing
    for (auto const s : {k_alpha_with_option, k_aside, k_under, k_zeta})
        (void)sources.add(s);
    auto const program = sources.add(k_program);
    auto const files = cc::span<sgl::check::module_file const>(sources.files).subspan({.offset = 0, .size = 4});

    auto const beside = sgl::check::check(*checked, files, program);
    CHECK(beside.diagnostics.empty());
    CHECK(placed(beside) == k_order);

    auto const reached = sgl::check::check_modules(*checked, files, program);
    REQUIRE(reached.has_value());
    auto const behind_reached = sgl::check::check(reached.value(), files, program);
    CHECK(behind_reached.diagnostics.empty());
    CHECK(placed(behind_reached) == k_order);

    auto const whole = sgl::check::check_library(*checked, files);
    REQUIRE(whole.has_value());
    auto const behind_whole = sgl::check::check(whole.value(), files, program);
    CHECK(behind_whole.diagnostics.empty());
    CHECK(placed(behind_whole) == k_order);
    // the whole library's own layer reaches no module, so it places no sampler
    CHECK(whole.value().module().file_samplers.empty());
}

TEST("sgl file samplers - a module of two files numbers them in the library's order, the program's file of a module "
     "last")
{
    // `under` is two files, its second given first; the program is a file of `zeta`, after zeta's library file
    constexpr cc::string_view under_more = "module under\nsampler wrapped:\n    filter = .nearest\n";
    constexpr cc::string_view program = R"(module zeta
use alpha
use under
sampler own:
    filter = .nearest
binding set:
    src: texture_2d[float4]
    dst: out image_2d[.rgba8_unorm]
@compute(8, 8) fun cs(@thread_id id: int3){set}:
    let uv = float2(0.5, 0.5)
    let a = set.src.sample(uv, alpha.soft, level = 0.0)
    let b = set.src.sample(uv, sharp, level = 0.0)
    let c = set.src.sample(uv, under.clamped, level = 0.0)
    let d = set.src.sample(uv, own, level = 0.0)
    let e = set.src.sample(uv, under.wrapped, level = 0.0)
    set.dst.store(int2(id.x, id.y), a + b + c + d + e)
)";
    sgl::library_file const library[] = {{.name = "zeta.sgl", .source = k_zeta},
                                         {.name = "under_more.sgl", .source = under_more},
                                         {.name = "aside.sgl", .source = k_aside},
                                         {.name = "alpha.sgl", .source = k_alpha},
                                         {.name = "under.sgl", .source = k_under}};
    // a sampler of the program's own module is described by its bare name
    constexpr auto order = cc::string_view("alpha.soft#0, under.wrapped#1, under.clamped#2, sharp#3, own#4");
    CHECK(described(library, program) == order);
    CHECK(compiled(library, program) == order);
    // a program of a module with library files never continues from a layer (`may_layer`), so it is checked beside
}

TEST("sgl file samplers - a link's leading file numbers its samplers as it is compiled alone, by reach")
{
    // the vertex stage's file leads (LINK-3): its whole table is what describe says of it, `under`'s before `zeta`'s
    constexpr cc::string_view bindings = "module bindings\nbinding tex:\n    map: texture_2d[float4]\n";
    constexpr cc::string_view edge = "module edge\n"
                                     "@vertex struct corner:\n    at: pos3\n"
                                     "struct shaded:\n    @position position: hpos4\n    uv: float2\n"
                                     "@pixel struct target:\n    color: float4\n";
    constexpr cc::string_view vs
        = "use bindings\nuse edge\nuse zeta\nuse alpha\n"
          "@vertex fun vs(v: edge.corner){bindings.tex} -> edge.shaded:\n"
          "    let h = bindings.tex.map.sample(float2(0.5), zeta.sharp, level = 0.0)\n"
          "    let g = bindings.tex.map.sample(float2(0.5), alpha.soft, level = 0.0)\n"
          "    return {position = hpos4(v.at.x, v.at.y + h.x + g.x, v.at.z, 1.0), uv = float2(0.0)}\n";
    // the pixel stage's file reaches `under` alone, where it is index 0
    constexpr cc::string_view ps = "use bindings\nuse edge\nuse under\n"
                                   "@pixel fun ps(p: edge.shaded){bindings.tex} -> edge.target:\n"
                                   "    return {color = bindings.tex.map.sample(p.uv, under.clamped)}\n";
    sgl::library_file const library[]
        = {{.name = "aside.sgl", .source = k_aside}, {.name = "bindings.sgl", .source = bindings},
           {.name = "zeta.sgl", .source = k_zeta},   {.name = "alpha.sgl", .source = k_alpha_with_option},
           {.name = "edge.sgl", .source = edge},     {.name = "under.sgl", .source = k_under},
           {.name = "draw/vs.sgl", .source = vs},    {.name = "draw/ps.sgl", .source = ps}};
    CHECK(described(library, vs) == "alpha.soft#0, under.clamped#1, zeta.sharp#2");
    CHECK(described(library, ps) == "under.clamped#0");

    sgl::link_entry const entries[] = {
        {.source_name = "draw/ps.sgl", .entry_point = "ps"},
        {.source_name = "draw/vs.sgl", .entry_point = "vs"},
    };
    auto const r = sgl::link({.name = "deck", .entries = entries, .library = library});
    if (r.has_error())
        FAIL(r.error());
    auto map = cc::string();
    for (auto const& s : r.value().map().samplers)
        map.appendf("{}{}@{}", map.empty() ? "" : ", ", s.symbol, s.slot);
    CHECK(map == "alpha.soft@0, under.clamped@1, zeta.sharp@2");
    auto renumbered = cc::string();
    for (auto const& n : r.value().map().renumbered)
        renumbered.appendf("{}{}", renumbered.empty() ? "" : ", ", n);
    CHECK(renumbered == "draw/ps.sgl:ps");
}
