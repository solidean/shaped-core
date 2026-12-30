#include "prelude.hh"

#include <clean-core/common/macros.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/string/char_predicates.hh>
#include <clean-core/string/format.hh>
#include <clean-core/string/string.hh>
#include <clean-core/string/uri.hh>
#include <shaped-graphics-language/ast/build.hh>
#include <shaped-graphics-language/builtins/registry.hh>
#include <shaped-graphics-language/check/check.hh>
#include <shaped-graphics-language/driver/library_file.hh>

cc::span<sgl::prelude_file const> sgl::prelude_files()
{
    // Kept beside `builtins::default_registry()` for the same reason: generated once, immutable, and needed by every compile.
    static auto const builtins_text = builtins::default_registry().prelude_text();
    static prelude_file const files[] = {
        {.name = "builtins.sgl", .source = builtins_text},
        {.name = "core.sgl", .source = impl::embedded_core_prelude()},
        {.name = "raytracing.sgl", .source = impl::embedded_raytracing_prelude()},
        {.name = "geometry.sgl", .source = impl::embedded_geometry_prelude()},
        // last, since its test checks it as the source behind the others
        {.name = "tessellation.sgl", .source = impl::embedded_tessellation_prelude()},
    };
    return files;
}

cc::span<sgl::library_file const> sgl::shipped_library()
{
    static library_file const files[] = {
        {.name = "accel.sgl", .source = impl::embedded_accel_module()},
    };
    return files;
}

cc::span<sgl::parsed_prelude_file const> sgl::parsed_prelude()
{
    static auto const parsed = []
    {
        auto out = cc::vector<parsed_prelude_file>();
        // the registry parsed its own text already, to read each record's names back
        auto const& registry = builtins::default_registry();
        out.push_back({.file = registry.parsed, .ast = registry.parsed_ast});
        for (auto const& f : prelude_files().subspan(1))
        {
            auto file = parse(f.source);
            auto ast = ast::build(file);
            out.push_back({.file = cc::move(file), .ast = cc::move(ast)});
        }
        return out;
    }();
    return parsed;
}

sgl::check::checked_prelude const* sgl::checked_prelude()
{
    static auto const checked = []
    {
        auto files = cc::vector<check::module_file>();
        for (auto const& f : parsed_prelude())
            files.push_back({.file = f.file, .ast = f.ast});
        return check::check_prelude(files, builtins::default_registry());
    }();
    return checked.has_value() ? &checked.value() : nullptr;
}

namespace
{
/// `path` spelled one way: a `file://` uri decoded to its path, `/` as the separator, no `.`, `..` or empty segment
/// that a lexical reading removes, a lower-case drive letter, and lower case throughout on Windows.
/// A uri that does not decode stays as written, so it matches only itself.
[[nodiscard]] cc::string normalized(cc::string_view path)
{
    auto text = cc::string(path);
    if (constexpr auto scheme = cc::string_view("file://"); path.starts_with(scheme))
    {
        if (auto decoded = cc::percent_decode(path.subview(scheme.size())); decoded.has_value())
        {
            text = cc::move(decoded.value());
            // `/c:/x` is the Windows path `c:/x`
            if (text.size() >= 3 && text[0] == '/' && text[2] == ':')
                text = text.substring(1);
        }
    }
    for (auto i = sgl::isize(0); i < text.size(); ++i)
    {
        if (text[i] == '\\')
            text[i] = '/';
#ifdef CC_OS_WINDOWS
        text[i] = cc::to_lower(text[i]);
#endif
    }
    // a drive letter names one drive in either case, also where a build that is not Windows reads a Windows path
    if (text.size() >= 2 && text[1] == ':' && (cc::is_lower(text[0]) || cc::is_upper(text[0])))
        text[0] = cc::to_lower(text[0]);

    auto segments = cc::vector<cc::string_view>();
    auto rest = cc::string_view(text);
    while (!rest.empty())
    {
        auto const end = rest.find('/');
        auto const segment = end < 0 ? rest : rest.subview({.offset = 0, .size = end});
        rest = end < 0 ? cc::string_view() : rest.subview(end + 1);
        if (segment.empty() || segment == ".")
            continue;
        if (segment == ".." && !segments.empty() && segments.back() != "..")
            segments.remove_back();
        else
            segments.push_back(segment);
    }
    auto out = cc::string(text.starts_with("/") ? "/" : "");
    for (auto i = sgl::isize(0); i < segments.size(); ++i)
    {
        if (i > 0)
            out += '/';
        out += segments[i];
    }
    return out;
}
} // namespace

bool sgl::is_same_path(cc::string_view a, cc::string_view b)
{
    return normalized(a) == normalized(b);
}

sgl::i32 sgl::prelude_file_of(cc::string_view path)
{
    auto const given = normalized(path);
    auto const files = prelude_files();
    for (auto i = isize(0); i < files.size(); ++i)
        if (given.ends_with(normalized(cc::format("/shaped-graphics-language/prelude/{}", files[i].name))))
            return i32(i);
    return -1;
}

sgl::i32 sgl::shipped_library_file_of(cc::string_view path)
{
    auto const given = normalized(path);
    auto const files = shipped_library();
    for (auto i = isize(0); i < files.size(); ++i)
        if (given.ends_with(normalized(cc::format("/shaped-graphics-language/prelude/{}", files[i].name))))
            return i32(i);
    return -1;
}
