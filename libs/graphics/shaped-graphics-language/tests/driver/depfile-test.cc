#include <clean-core/container/vector.hh>
#include <nexus/test.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>
#include <shaped-graphics-language/driver/depfile.hh>
#include <shaped-graphics-language/driver/library_file.hh>

namespace
{
auto const k_library = cc::vector<sgl::library_file>{
    {.name = "lib/deep.sgl", .source = "module dep.deep\nfun one() -> float => 1.0\n"},
    {.name = "lib/top.sgl", .source = "module dep_top\nuse dep.deep\nfun two() -> float => deep.one() * 2.0\n"},
    {.name = "lib/top_more.sgl", .source = "module dep_top\nfun three() -> float => 3.0\n"},
    {.name = "lib/aside.sgl", .source = "module dep_aside\nfun four() -> float => 4.0\n"},
};

cc::string joined(cc::span<cc::string const> list)
{
    auto out = cc::string();
    for (auto const& s : list)
        out.appendf("{}\n", s);
    return out;
}

/// The dependencies of `source`, compiled as `lib/main.sgl`.
cc::string dependencies(cc::string_view source, cc::string_view manifest_dir)
{
    auto const r = sgl::compile_to_text(
        {.source = source, .source_name = "lib/main.sgl", .library = k_library, .entry_point = "cs"});
    if (r.has_error())
        return r.error();
    return joined(sgl::dependencies_of(r.value(), "lib/main.sgl", k_library, manifest_dir));
}

/// A source whose entry point writes `value`, behind `lines`.
cc::string program(cc::string_view lines, cc::string_view value)
{
    return cc::format("{}binding set:\n    dst: out image_2d[.rgba8_unorm]\n"
                      "@compute(8, 8) fun cs(@thread_id id: int3){{set}}:\n"
                      "    let v = {}\n    set.dst.store(int2(id.x, id.y), float4(v, v, v, 1.0))\n",
                      lines, value);
}
} // namespace

TEST("sgl depfile - a compile depends on its source, the files it reached and their modules' manifests alone")
{
    auto const source = program("use dep_top\n", "dep_top.two()");
    auto const files = cc::string("lib/main.sgl\nlib/top.sgl\nlib/top_more.sgl\nlib/deep.sgl\n");
    CHECK(dependencies(source, "") == files);
    CHECK(dependencies(source, "man")
          == cc::format("{}man/sgl-module.dep_top.manifest\nman/sgl-module.dep.deep.manifest\n", files));
    // nothing used, nothing but itself
    CHECK(dependencies(program("", "1.0"), "man") == "lib/main.sgl\n");
}

TEST("sgl depfile - a source of a module depends on that module's manifest, whether or not it has another file yet")
{
    CHECK(dependencies(program("module dep_own\n", "1.0"), "man") == "lib/main.sgl\nman/sgl-module.dep_own.manifest\n");
    CHECK(dependencies(program("module dep_aside\n", "four()"), "man")
          == "lib/main.sgl\nlib/aside.sgl\nman/sgl-module.dep_aside.manifest\n");
}

TEST("sgl depfile - a module SGL ships has a manifest to depend on, and no file")
{
    CHECK(dependencies(program("use accel\n", "1.0"), "man") == "lib/main.sgl\nman/sgl-module.accel.manifest\n");
}

TEST("sgl depfile - the text escapes what a depfile reads as syntax, and names an input once")
{
    auto const inputs = cc::vector<cc::string>{"a b.sgl", "C:/x/#1.sgl", "a b.sgl", "$v.sgl"};
    CHECK(sgl::depfile_text("out dir/x.dxil", inputs)
          == "out\\ dir/x.dxil: \\\n  a\\ b.sgl \\\n  C:/x/\\#1.sgl \\\n  $$v.sgl\n");
    CHECK(sgl::depfile_text("x", {}) == "x:\n");
#ifdef CC_OS_WINDOWS
    auto const native = cc::vector<cc::string>{"C:\\x\\a.sgl", "C:/x/a.sgl"};
    CHECK(sgl::depfile_text("x", native) == "x: \\\n  C:/x/a.sgl\n");
#endif
}
