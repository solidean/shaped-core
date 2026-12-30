#include "module_manifest.hh"

#include <clean-core/algorithm/sort.hh>
#include <clean-core/container/map.hh>
#include <clean-core/string/format.hh>
#include <shaped-graphics-language/ast/build.hh>
#include <shaped-graphics-language/check/impl/checker.hh>
#include <shaped-graphics-language/driver/library_file.hh>
#include <shaped-graphics-language/driver/prelude.hh>
#include <shaped-graphics-language/syntax/parsed_file.hh>

namespace
{
constexpr cc::string_view k_prefix = "sgl-module.";
constexpr cc::string_view k_suffix = ".manifest";

/// The module `source` belongs to, as the compile reads it; empty without one.
cc::string module_of(cc::string_view source)
{
    auto const file = sgl::parse(cc::string(source));
    auto const ast = sgl::ast::build(file);
    return sgl::check::impl::module_name_of({.file = file, .ast = ast});
}
} // namespace

cc::string sgl::module_manifest_name(cc::string_view module)
{
    auto name = cc::string(k_prefix);
    for (auto const c : module)
    {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.')
            name += c;
        else if (c >= 'A' && c <= 'Z')
        {
            name += '-';
            name += char(c - 'A' + 'a');
        }
        else
            name.appendf("={:02x}", u8(c));
    }
    name += k_suffix;
    return name;
}

bool sgl::is_module_manifest_name(cc::string_view file_name)
{
    return file_name.size() > k_prefix.size() + k_suffix.size() && file_name.starts_with(k_prefix)
        && file_name.ends_with(k_suffix);
}

cc::vector<sgl::module_manifest> sgl::module_manifests(cc::span<library_file const> library)
{
    auto result = cc::vector<module_manifest>();
    auto index_of = cc::map<cc::string, isize>();
    auto const manifest_of = [&](cc::string const& module) -> module_manifest&
    {
        if (auto const* const at = index_of.get_ptr(module); at != nullptr)
            return result[*at];
        index_of[module] = result.size();
        result.push_back(
            {.module = module, .file_name = module_manifest_name(module), .text = cc::format("module {}\n", module)});
        return result.back();
    };
    for (auto const& f : library)
        if (auto const module = module_of(f.source); !module.empty())
            manifest_of(module).text.appendf("file {}\n", f.name);
    for (auto const& f : shipped_library())
        (void)manifest_of(module_of(f.source));
    cc::sort(result, [](module_manifest const& a, module_manifest const& b) { return a.module < b.module; });
    return result;
}
