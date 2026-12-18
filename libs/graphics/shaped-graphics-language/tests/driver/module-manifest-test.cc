#include <clean-core/container/vector.hh>
#include <nexus/test.hh>
#include <shaped-graphics-language/driver/library_file.hh>
#include <shaped-graphics-language/driver/module_manifest.hh>

namespace
{
/// The manifest of `module` among `library`'s, empty where it has none.
[[nodiscard]] cc::string text_of(cc::span<sgl::library_file const> library, cc::string_view module)
{
    for (auto const& m : sgl::module_manifests(library))
        if (m.module == module)
        {
            CHECK(m.file_name == sgl::module_manifest_name(module));
            return m.text;
        }
    return {};
}
} // namespace

TEST("sgl module manifests - one per module, listing its files in the library's order")
{
    auto const library = cc::vector<sgl::library_file>{
        {.name = "b/view.sgl", .source = "module view\nfun f() -> float => 1.0\n"},
        {.name = "a/scene.sgl", .source = "// a comment first\nmodule sv.scene\nuse view\n"},
        {.name = "a/view_more.sgl", .source = "module view\nfun g() -> float => 2.0\n"},
        {.name = "a/program.sgl", .source = "use view\nfun h() -> float => view.f()\n"},
    };
    auto const manifests = sgl::module_manifests(library);
    // `accel`, which SGL ships, then the library's own
    REQUIRE(manifests.size() == 3);
    CHECK(manifests[0].module == "accel");
    CHECK(manifests[0].text == "module accel\n");
    CHECK(manifests[1].module == "sv.scene");
    CHECK(manifests[1].file_name == "sgl-module.sv.scene.manifest");
    CHECK(manifests[1].text == "module sv.scene\nfile a/scene.sgl\n");
    CHECK(manifests[2].module == "view");
    CHECK(manifests[2].text == "module view\nfile b/view.sgl\nfile a/view_more.sgl\n");
}

TEST("sgl module manifests - an edit inside a file changes none, and a file that joins or leaves a module changes its "
     "own")
{
    auto library = cc::vector<sgl::library_file>{
        {.name = "view.sgl", .source = "module view\nfun f() -> float => 1.0\n"},
        {.name = "light.sgl", .source = "module light\n"},
    };
    auto const view = text_of(library, "view");
    auto const light = text_of(library, "light");

    // a body, and one that no longer parses: which shaders that breaks is for their own compiles to say
    library[0].source = "module view\nfun f() -> float => 2.0\n";
    CHECK(text_of(library, "view") == view);
    library[0].source = "module view\nfun f( -> => \n";
    CHECK(text_of(library, "view") == view);

    library.push_back({.name = "view_more.sgl", .source = "module view\n"});
    CHECK(text_of(library, "view") != view);
    CHECK(text_of(library, "light") == light);

    // moved from one module to another, both change
    library[2].source = "module light\n";
    CHECK(text_of(library, "view") == view);
    CHECK(text_of(library, "light") != light);

    // a file of a module SGL ships
    CHECK(text_of(library, "accel") == "module accel\n");
    library[2].source = "module accel\n";
    CHECK(text_of(library, "accel") == "module accel\nfile view_more.sgl\n");
}

TEST("sgl module manifests - two modules never share a file name, whatever the filesystem does with case")
{
    CHECK(sgl::module_manifest_name("view") == "sgl-module.view.manifest");
    CHECK(sgl::module_manifest_name("View") == "sgl-module.-view.manifest");
    CHECK(sgl::module_manifest_name("my_lib.v2") == "sgl-module.my_lib.v2.manifest");
    CHECK(sgl::module_manifest_name("a/b") == "sgl-module.a=2fb.manifest");

    CHECK(sgl::is_module_manifest_name("sgl-module.view.manifest"));
    CHECK(!sgl::is_module_manifest_name("sgl-module..manifest"));
    CHECK(!sgl::is_module_manifest_name("view.manifest"));
    CHECK(!sgl::is_module_manifest_name("sgl-module.view.txt"));
}
