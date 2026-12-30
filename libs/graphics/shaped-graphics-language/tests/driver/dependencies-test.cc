#include <clean-core/container/vector.hh>
#include <nexus/test.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>
#include <shaped-graphics-language/driver/dependencies.hh>
#include <shaped-graphics-language/driver/library_file.hh>
#include <shaped-graphics-language/driver/link.hh>
#include <shaped-graphics-language/driver/module_manifest.hh>

using namespace cc::primitive_defines;

namespace
{
auto const k_library = cc::vector<sgl::library_file>{
    {.name = "lib/deep.sgl", .source = "module dep.deep\nfun one() -> float => 1.0\n"},
    {.name = "lib/top.sgl", .source = "module dep_top\nuse dep.deep\nfun two() -> float => deep.one() * 2.0\n"},
    {.name = "lib/top_more.sgl", .source = "module dep_top\nfun three() -> float => 3.0\n"},
    {.name = "lib/aside.sgl", .source = "module dep_aside\nfun four() -> float => 4.0\n"},
};

cc::string paths_of(cc::span<sgl::dependency const> list)
{
    auto out = cc::string();
    for (auto const& d : list)
        out.appendf("{}\n", d.path);
    return out;
}

/// The dependencies of `source`, compiled as `lib/main.sgl`.
cc::string dependencies(cc::string_view source, cc::string_view manifest_dir)
{
    auto const request
        = sgl::text_request{.source = source, .source_name = "lib/main.sgl", .library = k_library, .entry_point = "cs"};
    auto const r = sgl::compile_to_text(request);
    if (r.has_error())
        return r.error();
    return paths_of(sgl::dependencies_of(r.value(), request, manifest_dir));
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

TEST("sgl dependencies - a compile depends on its source, the files it reached and their modules' manifests alone")
{
    auto const source = program("use dep_top\n", "dep_top.two()");
    auto const files = cc::string("lib/main.sgl\nlib/top.sgl\nlib/top_more.sgl\nlib/deep.sgl\n");
    CHECK(dependencies(source, "") == files);
    CHECK(dependencies(source, "man")
          == cc::format("{}man/sgl-module.dep_top.manifest\nman/sgl-module.dep.deep.manifest\n", files));
    // nothing used, nothing but itself
    CHECK(dependencies(program("", "1.0"), "man") == "lib/main.sgl\n");
}

TEST("sgl dependencies - a source of a module depends on that module's manifest, whether or not it has another file "
     "yet")
{
    CHECK(dependencies(program("module dep_own\n", "1.0"), "man") == "lib/main.sgl\nman/sgl-module.dep_own.manifest\n");
    CHECK(dependencies(program("module dep_aside\n", "four()"), "man")
          == "lib/main.sgl\nlib/aside.sgl\nman/sgl-module.dep_aside.manifest\n");
}

TEST("sgl dependencies - a module SGL ships has a manifest to depend on, and no file")
{
    CHECK(dependencies(program("use accel\n", "1.0"), "man") == "lib/main.sgl\nman/sgl-module.accel.manifest\n");
}

TEST("sgl dependencies - the text escapes what a depfile reads as syntax, and names an input once")
{
    auto const inputs = cc::vector<sgl::dependency>{{.path = "a b.sgl"},
                                                    {.path = "C:/x/#1.sgl"},
                                                    {.path = "a b.sgl"},
                                                    {.path = "$v.sgl"}};
    CHECK(sgl::depfile_text("out dir/x.dxil", inputs)
          == "out\\ dir/x.dxil: \\\n  a\\ b.sgl \\\n  C:/x/\\#1.sgl \\\n  $$v.sgl\n");
    CHECK(sgl::depfile_text("x", {}) == "x:\n");
#ifdef CC_OS_WINDOWS
    auto const native = cc::vector<sgl::dependency>{{.path = "C:\\x\\a.sgl"}, {.path = "C:/x/a.sgl"}};
    CHECK(sgl::depfile_text("x", native) == "x: \\\n  C:/x/a.sgl\n");
#endif
}

namespace
{
/// One compile a cache keeps: what it depended on, each with its hash, and what it made.
struct kept_compile
{
    cc::vector<sgl::dependency> dependencies;
    cc::string text;
};

/// The hash `path` has in `library` now, a manifest in `man/` included; none where no such file is.
cc::optional<cc::hash128> hash_now(cc::span<sgl::library_file const> library, cc::string_view path)
{
    for (auto const& f : library)
        if (f.name == path)
            return sgl::content_hash(f.source);
    for (auto const& m : sgl::module_manifests(library))
        if (cc::format("man/{}", m.file_name) == path)
            return sgl::content_hash(m.text);
    return {};
}

/// Compiles `lib/main.sgl`, a file of `library`, as a build would; none where it does not compile.
cc::optional<kept_compile> compile(cc::span<sgl::library_file const> library)
{
    auto source = cc::string_view();
    for (auto const& f : library)
        if (f.name == "lib/main.sgl")
            source = f.source;
    auto const request
        = sgl::text_request{.source = source, .source_name = "lib/main.sgl", .library = library, .entry_point = "cs"};
    auto const r = sgl::compile_to_text(request);
    if (r.has_error())
        return {};
    auto result = kept_compile{.dependencies = sgl::dependencies_of(r.value(), request, "man"), .text = r.value().text};
    for (auto& d : result.dependencies)
    {
        auto const now = hash_now(library, d.path);
        REQUIRE(now.has_value());
        if (d.hash.has_value())
            CHECK(d.hash.value() == now.value());
        d.hash = now;
    }
    return result;
}

bool still_stands(kept_compile const& kept, cc::span<sgl::library_file const> library)
{
    for (auto const& d : kept.dependencies)
        if (hash_now(library, d.path) != d.hash)
            return false;
    return true;
}
} // namespace

TEST("sgl dependencies - a kept compile whose dependencies all hash alike is what a fresh one makes")
{
    auto const main = program("use dep_top\nuse accel\n", "dep_top.two()");
    auto const with = [&](cc::span<sgl::library_file const> changed)
    {
        auto library = cc::vector<sgl::library_file>{{.name = "lib/main.sgl", .source = main}};
        for (auto const& f : k_library)
        {
            auto source = f.source;
            for (auto const& c : changed)
                if (c.name == f.name)
                    source = c.source;
            library.push_back({.name = f.name, .source = source});
        }
        for (auto const& c : changed)
            if (!c.name.starts_with("lib/main") && !hash_now(library, c.name).has_value())
                library.push_back(c);
        return library;
    };
    auto const kept = compile(with({}));
    REQUIRE(kept.has_value());
    CHECK(still_stands(kept.value(), with({})));

    struct edit
    {
        cc::string_view what;
        sgl::library_file file;
        bool stands = false;
    };
    edit const edits[] = {
        {"a module not reached, its body", {"lib/aside.sgl", "module dep_aside\nfun four() -> float => 5.0\n"}, true},
        {"a module not reached, broken", {"lib/aside.sgl", "module dep_aside\nfun four( -> => \n"}, true},
        {"a new module", {"lib/new.sgl", "module dep_new\nfun five() -> float => 5.0\n"}, true},
        {"a new file of a module not reached", {"lib/new.sgl", "module dep_aside\nfun five() -> float => 5.0\n"}, true},
        {"a new file of no module", {"lib/new.sgl", "fun five() -> float => 5.0\n"}, true},
        {"a file reached through another module", {"lib/deep.sgl", "module dep.deep\nfun one() -> float => 7.0\n"}},
        {"a new file of a reached module", {"lib/new.sgl", "module dep.deep\nfun one(x: int) -> float => 7.0\n"}},
        {"a file that leaves a reached module", {"lib/top_more.sgl", "module dep_aside\nfun three() -> float => 3.0\n"}},
        {"a file that joins one", {"lib/aside.sgl", "module dep_top\nfun four() -> float => 4.0\n"}},
        {"a file that joins a module SGL ships", {"lib/new.sgl", "module accel\nfun extra() -> float => 1.0\n"}},
    };
    for (auto const& e : edits)
    {
        auto const library = with(cc::span<sgl::library_file const>(&e.file, 1));
        auto const stands = still_stands(kept.value(), library);
        if (stands != e.stands)
            FAIL(cc::format("{}: the kept compile {}", e.what, stands ? "stands" : "does not stand"));
        if (!stands)
            continue;
        auto const fresh = compile(library);
        if (!fresh.has_value() || fresh.value().text != kept.value().text)
            FAIL(cc::format("{}: the kept compile stands, and a fresh one makes another text", e.what));
    }
}

TEST("sgl dependencies - requests that differ in any field but the library hash apart")
{
    sgl::check::option_value const option[] = {{.name = "a", .value = "bc"}};
    sgl::check::option_value const shifted[] = {{.name = "ab", .value = "c"}};
    sgl::check::feature_fill const fill[] = {{.f = sgl::check::feature::ray_query, .how = sgl::check::fill::nvapi}};
    auto const base = sgl::text_request{.source = "s", .source_name = "n", .entry_point = "e"};
    auto requests = cc::vector<sgl::text_request>();
    auto const vary = [&](auto change)
    {
        auto r = base;
        change(r);
        requests.push_back(r);
    };
    vary([](sgl::text_request&) {});
    vary([](sgl::text_request& r) { r.source = "s2"; });
    vary([](sgl::text_request& r) { r.source_name = "n2"; });
    vary([](sgl::text_request& r) { r.source = "sn", r.source_name = ""; });
    vary([](sgl::text_request& r) { r.entry_point = "e2"; });
    vary([](sgl::text_request& r) { r.stage = sgl::check::stage::pixel; });
    vary([](sgl::text_request& r) { r.target = sgl::emit::target::msl; });
    vary([&](sgl::text_request& r) { r.options = option; });
    vary([&](sgl::text_request& r) { r.options = shifted; });
    vary([](sgl::text_request& r) { r.run_tests = true; });
    vary([](sgl::text_request& r) { r.line_directives = true; });
    vary([](sgl::text_request& r) { r.diagnostics = true; });
    vary([](sgl::text_request& r) { r.guards_undefined = sgl::check::undefined_guard::abort; });
    vary([](sgl::text_request& r) { r.software_trace = true; });
    vary([](sgl::text_request& r) { r.weakens_float = true; });
    vary([](sgl::text_request& r) { r.float_floor = sgl::check::float_level::precise; });
    vary([](sgl::text_request& r) { r.device_features.set(sgl::check::feature::ray_query); });
    vary([&](sgl::text_request& r) { r.fills = fill; });
    vary([](sgl::text_request& r) { r.core.draw_start = sgl::check::fill::root_constant; });
    vary([](sgl::text_request& r) { r.core.wave_size = sgl::check::fill::none; });
    vary([](sgl::text_request& r) { r.native = sgl::emit::native_route::require; });
    vary([](sgl::text_request& r) { r.native_debug_info = sgl::emit::debug_info::lines; });
    vary([](sgl::text_request& r) { r.mesh = sgl::emit::mesh_form::compute; });
    vary([](sgl::text_request& r) { r.polyfill_vertex = "p"; });
    vary([](sgl::text_request& r) { r.polyfill_control = "p"; });
    vary([](sgl::text_request& r) { r.polyfill_task = "p"; });
    for (auto i = isize(0); i < requests.size(); ++i)
        for (auto k = isize(0); k < i; ++k)
            if (sgl::request_hash(requests[i]) == sgl::request_hash(requests[k]))
                FAIL(cc::format("requests {} and {} hash alike", k, i));

    auto behind_library = base;
    behind_library.library = k_library;
    CHECK(sgl::request_hash(behind_library) == sgl::request_hash(base));
}

TEST("sgl dependencies - an entry of a link group depends on what every entry of the group reaches")
{
    auto const calling = [](cc::string_view module, cc::string_view function)
    {
        return cc::format("require raytracing_pipeline\nuse {}\nstruct Call:\n    v: float = 0.0\n"
                          "@callable fun call(c: mut Call):\n    c.v = {}.{}()\ncallables calls = (call)\n",
                          module, module, function);
    };
    auto const top = calling("dep_top", "two");
    auto const aside = calling("dep_aside", "four");
    auto library
        = cc::vector<sgl::library_file>{{.name = "lib/a.sgl", .source = top}, {.name = "lib/b.sgl", .source = aside}};
    library.push_back_range(k_library);
    sgl::link_entry const entries[]
        = {{.source_name = "lib/a.sgl", .entry_point = "call"}, {.source_name = "lib/b.sgl", .entry_point = "call"}};
    sgl::emit::target const targets[] = {sgl::emit::target::hlsl_dx12};
    auto const request = sgl::link_request{.name = "g", .entries = entries, .library = library, .targets = targets};
    auto const linked = sgl::link(request);
    if (linked.has_error())
        FAIL(linked.error());
    auto const dependencies = sgl::dependencies_of(linked.value(), request, "man");
    CHECK(paths_of(dependencies)
          == "lib/a.sgl\nlib/top.sgl\nlib/top_more.sgl\nlib/deep.sgl\nlib/b.sgl\nlib/aside.sgl\n"
             "man/sgl-module.dep_top.manifest\nman/sgl-module.dep.deep.manifest\nman/sgl-module.dep_aside.manifest\n");
    CHECK(dependencies[0].hash == sgl::content_hash(top));
    // a group linked for its map alone depends on the same
    auto map_only = request;
    map_only.targets = {};
    auto const mapped = sgl::link(map_only);
    REQUIRE(mapped.has_value());
    CHECK(paths_of(sgl::dependencies_of(mapped.value(), map_only, "man")) == paths_of(dependencies));

    auto const hash = sgl::request_hash(request, 0, targets[0]);
    CHECK(sgl::request_hash(request, 1, targets[0]) != hash);
    CHECK(sgl::request_hash(request, 0, targets[0], {.diagnostics = true}) != hash);
    auto renamed = request;
    renamed.name = "h";
    CHECK(sgl::request_hash(renamed, 0, targets[0]) != hash);
    auto shorter = request;
    shorter.entries = cc::span<sgl::link_entry const>(entries, 1);
    CHECK(sgl::request_hash(shorter, 0, targets[0]) != hash);
    auto floored = request;
    floored.float_floor = sgl::check::float_level::precise;
    CHECK(sgl::request_hash(floored, 0, targets[0]) != hash);
}
