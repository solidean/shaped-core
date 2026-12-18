#include "../files.hh"
#include "../module_dirs.hh"

#include <clean-core/platform/file_path.hh>
#include <clean-core/string/format.hh>
#include <nexus/test.hh>

#include <filesystem>

using namespace cc::primitive_defines;

namespace
{
/// A directory of its own under the temp directory, deleted with it.
struct scratch_dir
{
    cc::string path = cc::temp_file_path("sgl-scan");

    scratch_dir() = default;
    scratch_dir(scratch_dir const&) = delete;
    scratch_dir& operator=(scratch_dir const&) = delete;
    ~scratch_dir()
    {
        auto ec = std::error_code();
        std::filesystem::remove_all(std::filesystem::path(path.c_str_materialize()), ec);
    }

    [[nodiscard]] cc::string file(cc::string_view name) const { return cc::format("{}/{}", path, name); }
    [[nodiscard]] std::filesystem::path fs_file(cc::string_view name) const
    {
        auto p = file(name);
        return std::filesystem::path(p.c_str_materialize());
    }
};

sgl_tool::module_library library_of(cc::vector<cc::string> names, cc::vector<cc::string> sources)
{
    auto library = sgl_tool::module_library{.names = cc::move(names), .sources = cc::move(sources)};
    for (auto i = isize(0); i < library.names.size(); ++i)
        library.files.push_back({.name = library.names[i], .source = library.sources[i]});
    return library;
}
} // namespace

TEST("sgl scan - writes what changed alone, and deletes the manifest of a module that is gone")
{
    auto const dir = scratch_dir();
    auto const out = dir.file("made/on/demand");
    auto const at = [&](cc::string_view name) { return cc::format("made/on/demand/{}", name); };

    auto const first
        = sgl_tool::write_module_manifests(out, library_of({"a.sgl", "b.sgl"}, {"module a\n", "module b\n"}));
    REQUIRE(first.has_value());
    CHECK(first.value().modules == 3); // `accel`, which SGL ships, too
    CHECK(first.value().changed == 3);
    CHECK(first.value().removed == 0);
    CHECK(sgl_tool::read_file(dir.file(at("sgl-module.a.manifest"))).value() == "module a\nfile a.sgl\n");

    // a build compares times, so an unchanged manifest keeps the one it had
    auto const old = std::filesystem::file_time_type::clock::now() - std::chrono::hours(1);
    std::filesystem::last_write_time(dir.fs_file(at("sgl-module.a.manifest")), old);
    auto const a_time = std::filesystem::last_write_time(dir.fs_file(at("sgl-module.a.manifest")));
    REQUIRE(sgl_tool::write_file(dir.file(at("notes.txt")), "kept").has_value());

    auto const second = sgl_tool::write_module_manifests(
        out, library_of({"a.sgl", "c.sgl", "c2.sgl"}, {"module a\nfun f() -> int => 1\n", "module c\n", "module c\n"}));
    REQUIRE(second.has_value());
    CHECK(second.value().modules == 3);
    CHECK(second.value().changed == 1);
    CHECK(second.value().removed == 1);
    CHECK(std::filesystem::last_write_time(dir.fs_file(at("sgl-module.a.manifest"))) == a_time);
    CHECK(sgl_tool::read_file(dir.file(at("sgl-module.c.manifest"))).value() == "module c\nfile c.sgl\nfile c2.sgl\n");
    CHECK(!std::filesystem::exists(dir.fs_file(at("sgl-module.b.manifest"))));
    CHECK(std::filesystem::exists(dir.fs_file(at("notes.txt"))));
}
