#include "analysis.hh"

#include "../module_dirs.hh"

#include <clean-core/string/format.hh>
#include <clean-core/string/uri.hh>
#include <clean-core/thread/mutex.hh>
#include <shaped-graphics-language/ast/build.hh>
#include <shaped-graphics-language/builtins/registry.hh>
#include <shaped-graphics-language/driver/prelude.hh>
#include <shaped-graphics-language/driver/shared_library.hh>
#include <shaped-graphics-language/test/run_tests.hh>

namespace
{
cc::mutex<cc::vector<cc::string>>& configured_module_dirs()
{
    static auto dirs = cc::mutex<cc::vector<cc::string>>();
    return dirs;
}

/// The `file://` uri of an absolute path, which a location in a module's file names.
/// Percent-encoded as a uri path, so a space or `#` stays in the path.
cc::string uri_of_path(cc::string_view path)
{
    auto slashed = cc::string(path);
    slashed.replace_all("\\", "/");
    auto const encoded = cc::percent_encode(slashed, cc::uri_component::path);
    return encoded.starts_with("/") ? cc::format("file://{}", encoded) : cc::format("file:///{}", encoded);
}
} // namespace

void sgl_lsp::set_module_dirs(cc::vector<cc::string> dirs)
{
    // the server analyzes many documents and every edit against one library, so it checks each library whole at once
    sgl::check_whole_libraries(true);
    configured_module_dirs().lock([&](cc::vector<cc::string>& d) { d = cc::move(dirs); });
}

cc::vector<cc::string> sgl_lsp::module_dirs()
{
    return configured_module_dirs().lock([](cc::vector<cc::string> const& d) { return d; });
}

sgl_lsp::prelude const& sgl_lsp::the_prelude()
{
    static auto const p = []
    {
        auto out = prelude{.files = sgl::parsed_prelude()};
        for (auto const& f : sgl::prelude_files())
        {
            out.names.push_back(cc::string(f.name));
            out.indices.push_back(lsp::text_index(f.source));
        }
        return out;
    }();
    return p;
}

cc::vector<sgl::check::module_file> sgl_lsp::analysis::module_files() const
{
    auto const& p = the_prelude();
    auto out = cc::vector<sgl::check::module_file>();
    for (auto i = isize(0); i < p.files.size(); ++i)
        out.push_back(i == own_file ? sgl::check::module_file{.file = file, .ast = ast}
                                    : sgl::check::module_file{.file = p.files[i].file, .ast = p.files[i].ast});
    // the library files the document reached, as the check placed them
    for (auto const i : module.library_files)
        out.push_back(library->files[i]);
    if (own_file < p.files.size())
        out.push_back({.file = empty_file, .ast = empty_ast});
    else
        out.push_back({.file = file, .ast = ast});
    return out;
}

cc::string_view sgl_lsp::analysis::text_of(i32 f) const
{
    auto const& p = the_prelude();
    if (f == own_file)
        return document->text;
    if (f < p.files.size())
        return cc::string_view(p.files[f].file.source);
    auto const reached = f - p.files.size();
    return reached < module.library_files.size()
             ? cc::string_view(library->files[module.library_files[reached]].file.source)
             : cc::string_view();
}

lsp::text_index const& sgl_lsp::analysis::index_of(i32 f) const
{
    auto const& p = the_prelude();
    if (f == own_file)
        return document->index;
    if (f < p.files.size())
        return p.indices[f];
    auto const reached = f - p.files.size();
    return reached < library_indices.size() ? library_indices[reached] : document->index;
}

cc::string sgl_lsp::analysis::uri_of(i32 f) const
{
    auto const& p = the_prelude();
    if (f == own_file)
        return document->uri;
    if (f < p.files.size())
        return p.uri_of(f);
    auto const reached = f - p.files.size();
    return reached < module.library_files.size() ? uri_of_path(library->names[module.library_files[reached]])
                                                 : document->uri;
}

bool sgl_lsp::is_module_document(cc::string_view uri)
{
    auto const read = sgl_tool::read_module_dirs(module_dirs());
    if (!read.has_value())
        return false;
    for (auto const& name : read.value().names)
        if (sgl::is_same_path(name, uri))
            return true;
    return false;
}

cc::shared_ptr<sgl_lsp::analysis> sgl_lsp::analyze(cc::shared_ptr<lsp::document> document, cc::span<open_text const> open)
{
    auto const& p = the_prelude();
    auto a = cc::make_shared<analysis>();
    a->document = cc::move(document);
    a->file = sgl::parse(a->document->text);
    a->ast = sgl::ast::build(a->file);
    a->empty_file = sgl::parse("");
    a->empty_ast = sgl::ast::build(a->empty_file);
    auto const own = sgl::prelude_file_of(a->document->uri);
    a->own_file = own >= 0 ? own : i32(p.files.size());

    auto const& prelude_files = p.files;
    auto files = cc::vector<sgl::check::module_file>();
    for (auto i = isize(0); i < prelude_files.size(); ++i)
        files.push_back(i == own ? sgl::check::module_file{.file = a->file, .ast = a->ast}
                                 : sgl::check::module_file{.file = prelude_files[i].file, .ast = prelude_files[i].ast});
    auto const behind = own >= 0 ? sgl::check::module_file{.file = a->empty_file, .ast = a->empty_ast}
                                 : sgl::check::module_file{.file = a->file, .ast = a->ast};
    auto const* const checked = own >= 0 ? nullptr : sgl::checked_prelude();

    // The prelude's own files are checked alone; any other document behind the modules of the configured directories,
    // its own file among them left out.
    // Parsed and checked once for every analysis that reads them the same, so an edit of the document checks it alone.
    if (own < 0)
        if (auto read = sgl_tool::read_module_dirs(module_dirs()); read.has_value())
        {
            auto& l = read.value();
            auto handed = cc::vector<sgl::library_file>();
            for (auto i = isize(0); i < l.names.size(); ++i)
            {
                // a module file open in the client is what the client shows, saved or not
                auto source = cc::string_view(l.sources[i]);
                for (auto const& o : open)
                    if (sgl::is_same_path(l.names[i], o.uri))
                        source = o.text;
                handed.push_back({.name = l.names[i], .source = source});
            }
            a->library = sgl::shared_library_of(handed, a->document->uri);
            if (a->library != nullptr && checked != nullptr)
                a->layer = sgl::layer_of(*a->library, behind);
        }
    auto const library = a->library != nullptr ? cc::span<sgl::check::module_file const>(a->library->files)
                                               : cc::span<sgl::check::module_file const>();
    a->module = a->layer != nullptr ? sgl::check::check(*a->layer->layer, library, behind)
              : checked != nullptr  ? sgl::check::check(*checked, library, behind)
                                    : sgl::check::check(files, library, behind, sgl::builtins::default_registry());
    for (auto const i : a->module.library_files)
        a->library_indices.push_back(lsp::text_index(a->library->files[i].file.source));
    if (own < 0)
        a->own_file = a->module.program_file();

    auto const user = a->user_file();
    for (auto const& d : a->file.diagnostics)
        a->diagnostics.push_back({.what = d, .file = user});
    for (auto const& d : a->ast.diagnostics)
        a->diagnostics.push_back({.what = d, .file = user});
    // a reached module's own parse errors, which the check did not see
    for (auto i = isize(0); i < a->module.library_files.size(); ++i)
    {
        auto const file = a->module.prelude_file_count() + i32(i);
        auto const& f = a->library->files[a->module.library_files[i]];
        for (auto const& d : f.file.diagnostics)
            a->diagnostics.push_back({.what = d, .file = file});
        for (auto const& d : f.ast.diagnostics)
            a->diagnostics.push_back({.what = d, .file = file});
    }
    for (auto const& d : a->module.diagnostics)
        a->diagnostics.push_back(d);
    sgl::test::contain_expected(a->module, a->diagnostics);
    return a;
}

sgl_lsp::analysis_cache::handle sgl_lsp::analysis_cache::of(lsp::snapshot const& snap, cc::string_view uri)
{
    auto document = snap.share(uri);
    if (!document)
        return {};
    auto& e = _entries[cc::string(uri)];
    if (e.document.get() != document.get() || !e.analysis || e.module_generation != _module_generation)
    {
        // every other open document as it stands now, which a module file among them is read as
        auto open = cc::vector<open_text>();
        for (auto const& other : snap.uris())
            if (other != uri)
                if (auto const* const d = snap.find(other))
                    open.push_back({.uri = d->uri, .text = d->text});
        e.document = document;
        e.module_generation = _module_generation;
        e.analysis = cc::make_async_lazy([document, open = cc::move(open)] { return analyze(document, open); });
    }
    return e.analysis;
}
