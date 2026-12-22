#include "module_dirs.hh"

#include "files.hh"

#include <clean-core/algorithm/sort.hh>
#include <clean-core/string/format.hh>
#include <shaped-graphics-language/driver/module_manifest.hh>

// TEMPORARY(debt-sgl-module-dirs-std-filesystem): clean-core has no directory listing yet.
// Once it has one, this file lists through it and drops <filesystem>.
#include <filesystem>

using namespace cc::primitive_defines;

cc::result<sgl_tool::module_library, cc::string> sgl_tool::read_module_dirs(cc::span<cc::string const> dirs)
{
    namespace fs = std::filesystem;
    auto result = module_library();
    for (auto const& dir : dirs)
    {
        auto ec = std::error_code();
        auto found = cc::vector<cc::string>();
        for (auto const& e : fs::directory_iterator(fs::path(cc::string(dir).c_str_materialize()), ec))
            if (e.is_regular_file() && e.path().extension() == ".sgl")
                found.push_back(cc::format("{}/{}", dir, e.path().filename().string().c_str()));
        if (ec)
            return cc::error(cc::format("cannot list module directory {}: {}", dir, ec.message().c_str()));
        // in a stable order, so a diagnostic about the library never depends on the filesystem's
        cc::sort(found);
        for (auto& path : found)
        {
            auto source = read_file(path);
            if (source.has_error())
                return cc::error(cc::format("cannot read {}: {}", path, source.error()));
            result.names.push_back(cc::move(path));
            result.sources.push_back(cc::move(source.value()));
        }
    }
    for (auto i = isize(0); i < result.names.size(); ++i)
        result.files.push_back({.name = result.names[i], .source = result.sources[i]});
    return result;
}

cc::vector<sgl::library_file> sgl_tool::files_but(module_library const& library, cc::string_view source)
{
    namespace fs = std::filesystem;
    auto const source_path = fs::path(cc::string(source).c_str_materialize());
    auto result = cc::vector<sgl::library_file>();
    for (auto const& f : library.files)
    {
        auto ec = std::error_code();
        if (!fs::equivalent(fs::path(cc::string(f.name).c_str_materialize()), source_path, ec))
            result.push_back(f);
    }
    return result;
}

cc::result<sgl_tool::written_manifests, cc::string> sgl_tool::write_module_manifests(cc::string_view out_dir,
                                                                                     module_library const& library)
{
    namespace fs = std::filesystem;
    auto const dir = fs::path(cc::string(out_dir).c_str_materialize());
    auto ec = std::error_code();
    fs::create_directories(dir, ec);
    if (ec)
        return cc::error(cc::format("cannot make the directory {}: {}", out_dir, ec.message().c_str()));

    auto const manifests = sgl::module_manifests(library.files);
    auto result = written_manifests{.modules = manifests.size()};
    for (auto const& m : manifests)
    {
        auto const path = cc::format("{}/{}", out_dir, m.file_name);
        if (auto const before = read_file(path); before.has_value() && before.value() == m.text)
            continue;
        if (auto const written = write_file(path, m.text); written.has_error())
            return cc::error(cc::format("cannot write {}: {}", path, written.error()));
        ++result.changed;
    }

    auto stale = cc::vector<fs::path>();
    for (auto const& e : fs::directory_iterator(dir, ec))
    {
        auto const name = cc::string(e.path().filename().string().c_str());
        auto is_kept = !sgl::is_module_manifest_name(name);
        for (auto const& m : manifests)
            is_kept = is_kept || m.file_name == name;
        if (!is_kept)
            stale.push_back(e.path());
    }
    if (ec)
        return cc::error(cc::format("cannot list {}: {}", out_dir, ec.message().c_str()));
    for (auto const& path : stale)
    {
        // one left behind would keep a shader that used the module from being built again
        if (!fs::remove(path, ec) || ec)
            return cc::error(cc::format("cannot delete {}: {}", path.string().c_str(), ec.message().c_str()));
        ++result.removed;
    }
    return result;
}
