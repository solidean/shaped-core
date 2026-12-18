#include "depfile.hh"

#include <clean-core/common/macros.hh>
#include <clean-core/container/set.hh>
#include <clean-core/string/format.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>
#include <shaped-graphics-language/driver/library_file.hh>
#include <shaped-graphics-language/driver/module_manifest.hh>

namespace
{
/// `path` as a depfile spells it.
cc::string escaped(cc::string_view path)
{
    auto result = cc::string();
    for (auto const c : path)
    {
#ifdef CC_OS_WINDOWS
        // a separator there, and an escape in a depfile
        if (c == '\\')
        {
            result += '/';
            continue;
        }
#endif
        if (c == ' ' || c == '#')
            result += '\\';
        else if (c == '$')
            result += '$';
        result += c;
    }
    return result;
}
} // namespace

cc::vector<cc::string> sgl::dependencies_of(emitted_source const& compiled,
                                            cc::string_view source_name,
                                            cc::span<library_file const> library,
                                            cc::string_view manifest_dir)
{
    auto result = cc::vector<cc::string>();
    result.push_back(cc::string(source_name));
    auto given = cc::set<cc::string>();
    for (auto const& f : library)
        given.insert(cc::string(f.name));
    for (auto const& name : compiled.library_files)
        if (given.contains(name))
            result.push_back(name);
    if (!manifest_dir.empty())
        for (auto const& module : compiled.modules)
            result.push_back(cc::format("{}/{}", manifest_dir, module_manifest_name(module)));
    return result;
}

cc::string sgl::depfile_text(cc::string_view output, cc::span<cc::string const> inputs)
{
    auto result = cc::format("{}:", escaped(output));
    auto written = cc::set<cc::string>();
    for (auto const& input : inputs)
    {
        auto path = escaped(input);
        if (written.contains(path))
            continue;
        result.appendf(" \\\n  {}", path);
        written.insert(cc::move(path));
    }
    result += "\n";
    return result;
}
