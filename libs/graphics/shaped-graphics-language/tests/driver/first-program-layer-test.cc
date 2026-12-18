#include "../check/check-test-support.hh"

#include <clean-core/thread/native_thread.hh>
#include <nexus/tests/thread_scope.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>
#include <shaped-graphics-language/driver/describe.hh>
#include <shaped-graphics-language/driver/shared_library.hh>

// A library's first program continues from a layer of the modules it reaches, and checks every module once the library
// serves several programs (`sgl::layer_of`).
// Behind either a program compiles alike, since a process building one shader takes the first and a long one the chain.
// They hold `sgl-library-checking`, as does every test that turns on a process-wide switch of it (artifacts kept).

using namespace sgl_test;

namespace
{
bool has_chain(sgl::shared_library const& l)
{
    return l.checked.lock([](sgl::shared_library::layers& x) { return x.has_tried_library; });
}
isize made_count(sgl::shared_library const& l)
{
    return l.checked.lock([](sgl::shared_library::layers& x) { return x.made.size(); });
}

/// Everything a host reads of one compile, as one string.
cc::string observed(cc::span<sgl::library_file const> library,
                    cc::string_view source,
                    cc::span<sgl::check::option_value const> options)
{
    auto const r = sgl::compile_to_text({.source = source,
                                         .source_name = "program.sgl",
                                         .library = library,
                                         .entry_point = "cs",
                                         .target = sgl::emit::target::hlsl_dx12,
                                         .options = options});
    if (r.has_error())
        return cc::format("error: {}", r.error());
    auto out = cc::string(r.value().text);
    for (auto const& b : r.value().bindings)
        out.appendf("\nbinding {} slot {} sampler {}", b.name, b.slot, b.is_file_sampler);
    for (auto const& o : r.value().options)
        out.appendf("\noption {}", o);
    for (auto const& w : r.value().warnings)
        out.appendf("\nwarning {}", w);
    for (auto const& f : r.value().library_files)
        out.appendf("\nfile {}", f);
    for (auto const& x : r.value().modules)
        out.appendf("\nmodule {}", x);
    auto const d = sgl::describe({.source = source, .source_name = "program.sgl", .library = library});
    if (d.has_error())
        out.appendf("\ndescribe error {}", d.error());
    else
        for (auto const& s : d.value().samplers)
            out.appendf("\ndescribed {}#{}", s.name, s.index);
    return out;
}

constexpr cc::string_view k_a = "module fpl_a\n@option const width = 2\nsampler soft:\n    filter = .linear\n"
                                "fun widen(x: float) -> float => x * float(width)\n";
constexpr cc::string_view k_b = "module fpl_b\nuse fpl_a\nfun twice(x: float) -> float => fpl_a.widen(x) * 2.0\n";
constexpr cc::string_view k_c = "module fpl_c\nuse fpl_b\nsampler hard:\n    filter = .nearest\n"
                                "fun aside() -> float => fpl_b.twice(3.0)\n";

constexpr cc::string_view k_program = R"(use fpl_b
use fpl_a
use accel
@option const own_scale = 1
sampler own:
    filter = .nearest
binding set:
    src: texture_2d[float4]
    dst: out image_2d[.rgba8_unorm]
@compute(8, 8) fun cs(@thread_id id: int3){set}:
    let r = accel.no_buffer().offset(4u)
    let s = set.src.sample(float2(0.5, 0.5), fpl_a.soft, level = 0.0) + set.src.sample(float2(0.5, 0.5), own, level = 0.0)
    let v = fpl_b.twice(float(r.address.x)) * float(own_scale)
    set.dst.store(int2(id.x, id.y), s + float4(v, v, v, 1.0))
)";
constexpr cc::string_view k_other = "use fpl_c\nuse accel\nfun g() -> float => fpl_c.aside()\n";
} // namespace

TEST("sgl shared library - a first program behind the layer of what it reaches compiles as behind the chain",
     exclusive("sgl-library-checking"))
{
    sgl::library_file const library[] = {{.name = "fpl_c.sgl", .source = k_c},
                                         {.name = "fpl_a.sgl", .source = k_a},
                                         {.name = "fpl_b.sgl", .source = k_b}};
    auto const shared = sgl::shared_library_of(library, "program.sgl", k_program);
    REQUIRE(shared != nullptr);
    sgl::check::option_value const own[] = {{.name = "own_scale", .value = "5"}};

    auto const first_plain = observed(library, k_program, {});
    auto const first_own = observed(library, k_program, own);
    CHECK(!has_chain(*shared));
    CHECK(made_count(*shared) == 1);

    auto const other_file = sgl::parse(k_other);
    auto const other_ast = sgl::ast::build(other_file);
    REQUIRE(sgl::layer_of(*shared, {.file = other_file, .ast = other_ast}) != nullptr);
    REQUIRE(has_chain(*shared));

    CHECK(observed(library, k_program, {}) == first_plain);
    CHECK(observed(library, k_program, own) == first_own);
}

TEST("sgl shared library - a first compile setting a library module's option compiles as one behind the chain",
     exclusive("sgl-library-checking"))
{
    // the same modules as above but for a comment, so this library is its own
    auto const a = cc::string(k_a) + "// own\n";
    // other names too: a library under names the process used before is an edit, which takes the chain at once
    sgl::library_file const library[] = {{.name = "opt/fpl_c.sgl", .source = k_c},
                                         {.name = "opt/fpl_a.sgl", .source = a},
                                         {.name = "opt/fpl_b.sgl", .source = k_b}};
    auto const shared = sgl::shared_library_of(library, "program.sgl", k_program);
    REQUIRE(shared != nullptr);
    sgl::check::option_value const set[] = {{.name = "fpl_a.width", .value = "7"}, {.name = "own_scale", .value = "3"}};
    sgl::check::option_value const bad[] = {{.name = "fpl_a.width", .value = "wide"}};
    auto const first_set = observed(library, k_program, set);
    auto const first_bad = observed(library, k_program, bad);
    // the second compile of the set with an option takes the chain, so only the first went beside the library
    auto const other_file = sgl::parse(k_other);
    auto const other_ast = sgl::ast::build(other_file);
    REQUIRE(sgl::layer_of(*shared, {.file = other_file, .ast = other_ast}) != nullptr);
    REQUIRE(has_chain(*shared));
    CHECK(observed(library, k_program, set) == first_set);
    CHECK(observed(library, k_program, bad) == first_bad);
}

TEST("sgl shared library - a library's first compile that sets a module's option takes the chain at once",
     exclusive("sgl-library-checking"))
{
    constexpr cc::string_view tuned = "module fpl_tuned\n@option const width = 2\n"
                                      "fun scale(x: float) -> float => x * float(width)\n";
    sgl::library_file const library[] = {{.name = "fpl_tuned.sgl", .source = tuned}};
    auto const shared = sgl::shared_library_of(library, "program.sgl");
    REQUIRE(shared != nullptr);
    auto const file = sgl::parse("use fpl_tuned\nfun f() -> float => fpl_tuned.scale(1.0)\n");
    auto const ast = sgl::ast::build(file);
    sgl::check::option_value const set[] = {{.name = "fpl_tuned.width", .value = "3"}};
    auto const layer = sgl::layer_of(*shared, {.file = file, .ast = ast}, set);
    CHECK(layer != nullptr);
    CHECK(has_chain(*shared));
    // no layer of the defaults is made first, which would serve nothing of this compile
    CHECK(made_count(*shared) == 0);
}

TEST("sgl shared library - first compiles of several sets at once each make a layer, and the chain lets them go",
     exclusive("sgl-library-checking"))
{
    constexpr cc::string_view m1 = "module fpl_p1\nfun one() -> float => 1.0\n";
    constexpr cc::string_view m2 = "module fpl_p2\nfun two() -> float => 2.0\n";
    constexpr cc::string_view m3 = "module fpl_p3\nfun three() -> float => 3.0\n";
    constexpr cc::string_view m4 = "module fpl_p4\nfun four() -> float => 4.0\n";
    sgl::library_file const library[] = {{.name = "fpl_p1.sgl", .source = m1},
                                         {.name = "fpl_p2.sgl", .source = m2},
                                         {.name = "fpl_p3.sgl", .source = m3},
                                         {.name = "fpl_p4.sgl", .source = m4}};
    auto const shared = sgl::shared_library_of(library, "program.sgl");
    REQUIRE(shared != nullptr);
    cc::string_view const sources[]
        = {"use fpl_p1\nfun f() -> float => fpl_p1.one()\n", "use fpl_p2\nfun f() -> float => fpl_p2.two()\n",
           "use fpl_p3\nfun f() -> float => fpl_p3.three()\n", "use fpl_p4\nfun f() -> float => fpl_p4.four()\n"};
    auto threads = cc::vector<cc::native_thread>();
    for (auto const s : sources)
        threads.push_back(cc::native_thread::start(nx::attributed_to_current_test(
            [&, s]
            {
                auto const file = sgl::parse(s);
                auto const ast = sgl::ast::build(file);
                (void)sgl::layer_of(*shared, {.file = file, .ast = ast});
            })));
    for (auto& t : threads)
        t.join();
    // then one more set, which makes the chain
    auto const file = sgl::parse("use fpl_p1\nuse fpl_p2\nfun f() -> float => fpl_p1.one()\n");
    auto const ast = sgl::ast::build(file);
    REQUIRE(sgl::layer_of(*shared, {.file = file, .ast = ast}) != nullptr);
    CHECK(has_chain(*shared));
    // the layers a racing start made are no longer needed once every program continues from the chain
    CHECK(made_count(*shared) == 0);
}
