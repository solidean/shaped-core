#include "server.hh"

#include "../build_stamp.hh"

#include <clean-core/record/log.hh>
#include <clean-core/thread/async_coroutine.hh>

using namespace cc::primitive_defines;

namespace sgl_lsp
{
/// `sgl/preludeText`: the text of an `sgl-prelude:` document, which a note into the prelude points at.
struct prelude_text_params
{
    cc::string uri;
};

[[nodiscard]] bool read(lsp::json::ref in, prelude_text_params& out)
{
    return lsp::json::read(in["uri"], out.uri);
}

struct prelude_text
{
    cc::string text;
};

void write_fields(lsp::json::writer& w, prelude_text const& v)
{
    lsp::json::put(w, "text", v.text);
}
} // namespace sgl_lsp

namespace
{
template <class R>
[[nodiscard]] cc::shared_async<lsp::answer<R>> answer_now(R value)
{
    return cc::make_async_from_value(lsp::answer<R>(cc::move(value)));
}

/// Why `a`, ready and without a value, has none.
template <class T>
[[nodiscard]] cc::string error_text_of(cc::async<T>& a)
{
    auto const* const e = a.try_error();
    return e != nullptr ? e->underlying().to_string() : cc::string("no value");
}

[[nodiscard]] lsp::response_error cancelled()
{
    return {.code = lsp::error_code::request_cancelled, .message = "cancelled"};
}

cc::shared_async<lsp::answer<lsp::semantic_tokens>> tokens_request(sgl_lsp::analysis_cache::handle a,
                                                                   lsp::position_encoding e,
                                                                   cc::shared_ptr<lsp::cancel_flag> flag)
{
    auto const& analysis = co_await a;
    if (flag->is_raised.load())
        co_return lsp::answer<lsp::semantic_tokens>(cc::error(cancelled()));
    co_return lsp::answer<lsp::semantic_tokens>(sgl_lsp::semantic_tokens_of(*analysis, e));
}

cc::shared_async<lsp::answer<cc::vector<lsp::inlay_hint>>> hints_request(sgl_lsp::analysis_cache::handle a,
                                                                         lsp::range visible,
                                                                         lsp::position_encoding e,
                                                                         cc::shared_ptr<lsp::cancel_flag> flag)
{
    auto const& analysis = co_await a;
    if (flag->is_raised.load())
        co_return lsp::answer<cc::vector<lsp::inlay_hint>>(cc::error(cancelled()));
    co_return lsp::answer<cc::vector<lsp::inlay_hint>>(sgl_lsp::inlay_hints_of(*analysis, visible, e));
}

cc::shared_async<lsp::answer<cc::vector<lsp::code_action>>> actions_request(sgl_lsp::analysis_cache::handle a,
                                                                            lsp::range around,
                                                                            lsp::position_encoding e,
                                                                            cc::shared_ptr<lsp::cancel_flag> flag)
{
    auto const& analysis = co_await a;
    if (flag->is_raised.load())
        co_return lsp::answer<cc::vector<lsp::code_action>>(cc::error(cancelled()));
    co_return lsp::answer<cc::vector<lsp::code_action>>(sgl_lsp::code_actions_of(*analysis, around, e));
}

/// A request about one position, answered by `feature` from the analysis of the version it was asked about.
template <class R>
cc::shared_async<lsp::answer<R>> position_request(sgl_lsp::analysis_cache::handle a,
                                                  lsp::position at,
                                                  lsp::position_encoding e,
                                                  cc::shared_ptr<lsp::cancel_flag> flag,
                                                  R (*feature)(sgl_lsp::analysis const&,
                                                               lsp::position,
                                                               lsp::position_encoding))
{
    auto const& analysis = co_await a;
    if (flag->is_raised.load())
        co_return lsp::answer<R>(cc::error(cancelled()));
    co_return lsp::answer<R>(feature(*analysis, at, e));
}
/// A request answered by `feature(analysis)` from the analysis of the version it was asked about.
template <class R, class F>
cc::shared_async<lsp::answer<R>> analysis_request(sgl_lsp::analysis_cache::handle a,
                                                  cc::shared_ptr<lsp::cancel_flag> flag,
                                                  F feature)
{
    auto const& analysis = co_await a;
    if (flag->is_raised.load())
        co_return lsp::answer<R>(cc::error(cancelled()));
    co_return lsp::answer<R>(feature(*analysis));
}
} // namespace

cc::unique_ptr<sgl_lsp::language_server> sgl_lsp::language_server::create()
{
    return cc::make_unique<language_server>();
}

sgl_lsp::language_server::language_server()
  : _server({
        .name = "sgl",
        .version = sgl_tool::version,
        .write_capabilities =
            [](lsp::json::writer& w)
        {
            w.begin_object("semanticTokensProvider");
            lsp::json::put(w, "legend", semantic_tokens_legend());
            w.write("full", true);
            w.end_object();
            w.write("inlayHintProvider", true);
            w.write("codeActionProvider", true);
            w.write("hoverProvider", true);
            w.write("definitionProvider", true);
            w.write("referencesProvider", true);
            w.write("documentFormattingProvider", true);
            w.write("documentSymbolProvider", true);
            w.write("foldingRangeProvider", true);
            w.write("workspaceSymbolProvider", true);
            w.begin_object("renameProvider");
            w.write("prepareProvider", true);
            w.end_object();
            w.begin_object("signatureHelpProvider");
            w.begin_array("triggerCharacters");
            w.write("(");
            w.write(",");
            w.end_array();
            w.end_object();
            w.begin_object("completionProvider");
            w.begin_array("triggerCharacters");
            w.write(".");
            w.end_array();
            w.end_object();
        },
    })
{
    _server.on_document([this](cc::string_view uri) { impl_on_document(uri); });
    _server.on_shutdown([this] { impl_stop_test_runs(); });

    _server.on_request<lsp::text_document_params>("textDocument/semanticTokens/full",
                                                  [this](lsp::request_context const& ctx, lsp::text_document_params p)
                                                  {
                                                      auto a = _analyses.of(_server.workspace().snapshot(), p.uri);
                                                      if (!a)
                                                          return answer_now(lsp::semantic_tokens());
                                                      return tokens_request(cc::move(a), _server.encoding(), ctx.flag);
                                                  });

    _server.on_request<lsp::inlay_hint_params>("textDocument/inlayHint",
                                               [this](lsp::request_context const& ctx, lsp::inlay_hint_params p)
                                               {
                                                   auto a = _analyses.of(_server.workspace().snapshot(), p.uri);
                                                   if (!a)
                                                       return answer_now(cc::vector<lsp::inlay_hint>());
                                                   return hints_request(cc::move(a), p.range, _server.encoding(),
                                                                        ctx.flag);
                                               });

    _server.on_request<lsp::code_action_params>("textDocument/codeAction",
                                                [this](lsp::request_context const& ctx, lsp::code_action_params p)
                                                {
                                                    auto a = _analyses.of(_server.workspace().snapshot(), p.uri);
                                                    if (!a)
                                                        return answer_now(cc::vector<lsp::code_action>());
                                                    return actions_request(cc::move(a), p.range, _server.encoding(),
                                                                           ctx.flag);
                                                });

    // hover, definition and completion: each one position, answered from the analysis of the version asked about
    _server.on_request<lsp::text_document_position_params>(
        "textDocument/hover",
        [this](lsp::request_context const& ctx, lsp::text_document_position_params p)
        {
            auto a = _analyses.of(_server.workspace().snapshot(), p.uri);
            if (!a)
                return answer_now(cc::optional<lsp::hover>());
            return position_request(cc::move(a), p.position, _server.encoding(), ctx.flag, &hover_of);
        });
    _server.on_request<lsp::text_document_position_params>(
        "textDocument/definition",
        [this](lsp::request_context const& ctx, lsp::text_document_position_params p)
        {
            auto a = _analyses.of(_server.workspace().snapshot(), p.uri);
            if (!a)
                return answer_now(cc::optional<lsp::location>());
            return position_request(cc::move(a), p.position, _server.encoding(), ctx.flag, &definition_of);
        });
    _server.on_request<lsp::text_document_position_params>(
        "textDocument/completion",
        [this](lsp::request_context const& ctx, lsp::text_document_position_params p)
        {
            auto a = _analyses.of(_server.workspace().snapshot(), p.uri);
            if (!a)
                return answer_now(cc::vector<lsp::completion_item>());
            return position_request(cc::move(a), p.position, _server.encoding(), ctx.flag, &completions_of);
        });

    _server.on_request<lsp::text_document_position_params>(
        "textDocument/signatureHelp",
        [this](lsp::request_context const& ctx, lsp::text_document_position_params p)
        {
            auto a = _analyses.of(_server.workspace().snapshot(), p.uri);
            if (!a)
                return answer_now(cc::optional<lsp::signature_help>());
            return position_request(cc::move(a), p.position, _server.encoding(), ctx.flag, &signature_help_of);
        });
    _server.on_request<lsp::reference_params>(
        "textDocument/references",
        [this](lsp::request_context const& ctx, lsp::reference_params p)
        {
            auto a = _analyses.of(_server.workspace().snapshot(), p.uri);
            if (!a)
                return answer_now(cc::vector<lsp::location>());
            return analysis_request<cc::vector<lsp::location>>(
                cc::move(a), ctx.flag, [p, e = _server.encoding()](analysis const& an)
                { return references_of(an, p.position, p.include_declaration, e); });
        });
    _server.on_request<lsp::text_document_position_params>(
        "textDocument/prepareRename",
        [this](lsp::request_context const& ctx, lsp::text_document_position_params p)
        {
            auto a = _analyses.of(_server.workspace().snapshot(), p.uri);
            if (!a)
                return answer_now(cc::optional<lsp::prepare_rename_result>());
            return position_request(cc::move(a), p.position, _server.encoding(), ctx.flag, &prepare_rename_of);
        });
    _server.on_request<lsp::rename_params>(
        "textDocument/rename",
        [this](lsp::request_context const& ctx, lsp::rename_params p)
        {
            auto a = _analyses.of(_server.workspace().snapshot(), p.uri);
            if (!a)
                return cc::make_async_from_value(lsp::answer<lsp::workspace_edit>(cc::error(
                    lsp::response_error{.code = lsp::error_code::request_failed, .message = "the document is not open"})));
            return analysis_request<lsp::workspace_edit>(cc::move(a), ctx.flag,
                                                         [p, e = _server.encoding()](analysis const& an)
                                                         { return rename_of(an, p.position, p.new_name, e); });
        });

    _server.on_request<lsp::text_document_params>(
        "textDocument/formatting",
        [this](lsp::request_context const& ctx, lsp::text_document_params p)
        {
            auto a = _analyses.of(_server.workspace().snapshot(), p.uri);
            if (!a)
                return answer_now(cc::vector<lsp::text_edit>());
            return analysis_request<cc::vector<lsp::text_edit>>(
                cc::move(a), ctx.flag, [e = _server.encoding()](analysis const& an) { return formatting_of(an, e); });
        });

    _server.on_request<lsp::text_document_params>("textDocument/documentSymbol",
                                                  [this](lsp::request_context const& ctx, lsp::text_document_params p)
                                                  {
                                                      auto a = _analyses.of(_server.workspace().snapshot(), p.uri);
                                                      if (!a)
                                                          return answer_now(cc::vector<lsp::document_symbol>());
                                                      return analysis_request<cc::vector<lsp::document_symbol>>(
                                                          cc::move(a), ctx.flag,
                                                          [e = _server.encoding()](analysis const& an)
                                                          { return document_symbols_of(an, e); });
                                                  });
    _server.on_request<lsp::text_document_params>("textDocument/foldingRange",
                                                  [this](lsp::request_context const& ctx, lsp::text_document_params p)
                                                  {
                                                      auto a = _analyses.of(_server.workspace().snapshot(), p.uri);
                                                      if (!a)
                                                          return answer_now(cc::vector<lsp::folding_range>());
                                                      return analysis_request<cc::vector<lsp::folding_range>>(
                                                          cc::move(a), ctx.flag,
                                                          [](analysis const& an) { return folding_ranges_of(an); });
                                                  });
    _server.on_request<lsp::workspace_symbol_params>(
        "workspace/symbol", [this](lsp::request_context const&, lsp::workspace_symbol_params p)
        { return answer_now(workspace_symbols_of(_server.workspace().snapshot(), p.query, _server.encoding())); });

    _server.on_request<prelude_text_params>(
        "sgl/preludeText",
        [](lsp::request_context const&, prelude_text_params const& p)
        {
            auto const& prelude = the_prelude();
            for (auto i = isize(0); i < prelude.names.size(); ++i)
                if (prelude.uri_of(i) == p.uri)
                    return answer_now(prelude_text{.text = prelude.files[i].file.source});
            return cc::make_async_from_value(lsp::answer<prelude_text>(cc::error(
                lsp::response_error{.code = lsp::error_code::invalid_params, .message = "no such prelude file"})));
        });
}

sgl_lsp::language_server::~language_server()
{
    impl_stop_test_runs();
}

void sgl_lsp::language_server::impl_stop_test_runs()
{
    for (auto const& [uri, stop] : _test_runs)
        stop->is_raised.store(true);
}

void sgl_lsp::language_server::impl_on_document(cc::string_view uri, bool refreshes)
{
    // an edit to a module file, its opening or its closing, changes what every document using it is checked against
    if (refreshes && is_module_document(uri))
    {
        _analyses.refresh_modules();
        for (auto const& other : _server.workspace().snapshot().uris())
            if (other != uri)
                impl_on_document(other, false);
    }

    // whatever still runs for the version before is worthless now
    if (auto* const previous = _test_runs.get_ptr(uri))
        (*previous)->is_raised.store(true);

    auto checking = _analyses.of(_server.workspace().snapshot(), uri);
    if (!checking)
    {
        // closed: its squiggles go with it
        _analyses.forget(uri);
        _test_runs.erase(uri);
        _server.notify("textDocument/publishDiagnostics", lsp::publish_diagnostics_params{.uri = cc::string(uri)});
        return;
    }

    auto stop = cc::make_shared<lsp::cancel_flag>();
    _test_runs[cc::string(uri)] = stop;
    auto const e = _server.encoding();
    auto const document = _server.workspace().snapshot().share(uri);
    _server.when_ready(cc::move(checking),
                       [this, stop, e, document](cc::async<cc::shared_ptr<analysis>>& checked)
                       {
                           // stale: a later version publishes in its place
                           if (stop->is_raised.load())
                               return;
                           if (!checked.has_value())
                           {
                               CC_LOG_ERROR("checking {} at version {} failed: {}", document->uri, document->version,
                                            error_text_of(checked));
                               return;
                           }
                           auto const& a = checked.value();
                           _server.notify("textDocument/publishDiagnostics",
                                          lsp::publish_diagnostics_params{.uri = a->document->uri,
                                                                          .version = a->document->version,
                                                                          .diagnostics = diagnostics_of(*a, {}, e)});

                           _server.when_ready(
                               run_tests(a, stop),
                               [this, stop, e, document](cc::async<test_run>& ran)
                               {
                                   if (stop->is_raised.load() || (ran.has_value() && ran.value().is_stopped))
                                       return;
                                   if (!ran.has_value())
                                   {
                                       CC_LOG_ERROR("running the tests of {} at version {} failed: {}", document->uri,
                                                    document->version, error_text_of(ran));
                                       return;
                                   }
                                   auto const& run = ran.value();
                                   auto const& a = *run.checked;
                                   _server.notify("textDocument/publishDiagnostics",
                                                  lsp::publish_diagnostics_params{
                                                      .uri = a.document->uri,
                                                      .version = a.document->version,
                                                      .diagnostics = diagnostics_of(a, run.results, e),
                                                  });
                                   _server.notify("sgl/checkResults", check_results_of(run, e));
                               });
                       });
}
