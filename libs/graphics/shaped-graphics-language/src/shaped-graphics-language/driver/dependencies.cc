#include "dependencies.hh"

#include <clean-core/common/macros.hh>
#include <clean-core/container/byte_stream_builder.hh>
#include <clean-core/container/set.hh>
#include <clean-core/string/format.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>
#include <shaped-graphics-language/driver/library_file.hh>
#include <shaped-graphics-language/driver/module_manifest.hh>

#include <type_traits>

using namespace cc::primitive_defines;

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

/// The files of `names` that `library` holds, then the manifests of `modules`.
void add_reached(cc::vector<sgl::dependency>& result,
                 cc::span<cc::string const> names,
                 cc::span<cc::string const> modules,
                 cc::span<sgl::library_file const> library,
                 cc::string_view manifest_dir)
{
    for (auto const& name : names)
        for (auto const& f : library)
            if (f.name == name)
            {
                result.push_back({.path = name, .hash = sgl::content_hash(f.source)});
                break;
            }
    if (!manifest_dir.empty())
        for (auto const& module : modules)
            result.push_back({.path = cc::format("{}/{}", manifest_dir, sgl::module_manifest_name(module))});
}

/// Writes what a request holds, each value so that no two requests write the same bytes.
struct request_writer
{
    cc::byte_stream_builder bytes;

    void add(cc::string_view s) { bytes.add_string(s); }
    void add(bool b) { bytes.add_bool(b); }
    void add(sgl::check::option_value const& o)
    {
        add(cc::string_view(o.name));
        add(cc::string_view(o.value));
    }
    void add(sgl::link_entry const& e)
    {
        auto const& [source_name, entry_point, stage, options] = e;
        add_all(source_name, entry_point, stage, options);
    }
    template <class T>
    void add(cc::span<T const> list)
    {
        bytes.add_pod(i64(list.size()));
        for (auto const& x : list)
            add(x);
    }
    template <class T>
    void add(T const& value)
    {
        static_assert(std::has_unique_object_representations_v<T>, "padding would make equal requests hash apart");
        bytes.add_pod(value);
    }
    template <class... Ts>
    void add_all(Ts const&... values)
    {
        (add(values), ...);
    }

    [[nodiscard]] cc::hash128 hash() const { return cc::hash128::create(bytes.written_bytes(), 0); }
};

/// A writer holding the compiler and which kind of request follows.
request_writer writer_of(cc::string_view kind)
{
    auto w = request_writer();
    w.add(kind);
    w.add(sgl::compiler_fingerprint());
    return w;
}
} // namespace

cc::hash128 sgl::content_hash(cc::string_view bytes)
{
    return cc::hash128::create(cc::as_bytes(bytes), 0);
}

cc::hash128 sgl::request_hash(text_request const& request)
{
    // every field by name, so one added to the request does not compile until it is hashed here
    auto const& [source, source_name, library, entry_point, stage, target, options, run_tests, line_directives,
                 diagnostics, guards_undefined, software_trace, weakens_float, float_floor, device_features, fills,
                 core, native, native_debug_info, mesh, polyfill_vertex, polyfill_control, polyfill_task] = request;
    (void)library;
    auto w = writer_of("text");
    w.add_all(source, source_name, entry_point, stage, target, options, run_tests, line_directives, diagnostics,
              guards_undefined, software_trace, weakens_float, float_floor, device_features, fills, core, native,
              native_debug_info, mesh, polyfill_vertex, polyfill_control, polyfill_task);
    return w.hash();
}

cc::hash128 sgl::request_hash(link_request const& request, isize entry, emit::target t, link_emit_options const& options)
{
    auto const& [name, entries, library, targets, device_features, float_floor] = request;
    (void)library;
    auto const& [line_directives, diagnostics, guards_undefined, software_trace, weakens_float, fills, core, native,
                 native_debug_info] = options;
    auto w = writer_of("link");
    w.add_all(name, entries, targets, device_features, float_floor, i64(entry), t, line_directives, diagnostics,
              guards_undefined, software_trace, weakens_float, fills, core, native, native_debug_info);
    return w.hash();
}

cc::vector<sgl::dependency> sgl::dependencies_of(emitted_source const& compiled,
                                                 text_request const& request,
                                                 cc::string_view manifest_dir)
{
    auto result = cc::vector<dependency>();
    result.push_back({.path = cc::string(request.source_name), .hash = content_hash(request.source)});
    add_reached(result, compiled.library_files, compiled.modules, request.library, manifest_dir);
    return result;
}

cc::vector<sgl::dependency> sgl::dependencies_of(link_result const& linked,
                                                 link_request const& request,
                                                 cc::string_view manifest_dir)
{
    auto result = cc::vector<dependency>();
    add_reached(result, linked.library_files(), linked.modules(), request.library, manifest_dir);
    return result;
}

cc::string sgl::depfile_text(cc::string_view output, cc::span<dependency const> inputs)
{
    auto result = cc::format("{}:", escaped(output));
    auto written = cc::set<cc::string>();
    for (auto const& input : inputs)
    {
        auto path = escaped(input.path);
        if (written.contains(path))
            continue;
        result.appendf(" \\\n  {}", path);
        written.insert(cc::move(path));
    }
    result += "\n";
    return result;
}
