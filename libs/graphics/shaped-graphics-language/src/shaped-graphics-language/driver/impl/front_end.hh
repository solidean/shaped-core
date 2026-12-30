#pragma once

#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/memory/shared_ptr.hh>
#include <clean-core/memory/unique_ptr.hh>
#include <clean-core/string/string.hh>
#include <clean-core/string/string_view.hh>
#include <shaped-graphics-language/ast/file_ast.hh>
#include <shaped-graphics-language/check/check.hh>
#include <shaped-graphics-language/check/checked_module.hh>
#include <shaped-graphics-language/driver/library_file.hh>
#include <shaped-graphics-language/driver/prelude.hh>
#include <shaped-graphics-language/driver/shared_library.hh>
#include <shaped-graphics-language/syntax/parsed_file.hh>

namespace sgl::driver::impl
{
/// One source checked against the prelude, which is what every driver starts from.
///
/// `module` refers into `files` and `asts`, so the three move together and are never copied apart.
/// A prelude file points into `parsed_prelude()`, shared by every compile; the rest into `owned_files` and `owned_asts`.
struct front_end
{
    cc::span<prelude_file const> prelude;
    cc::vector<parsed_file const*> files;
    cc::vector<ast::file_ast const*> asts;
    cc::vector<cc::unique_ptr<parsed_file>> owned_files;
    cc::vector<cc::unique_ptr<ast::file_ast>> owned_asts;
    /// The library files the check read, where they came from the process's cache rather than `owned_files`.
    cc::shared_ptr<shared_library const> library;
    /// The link whose layer the check continued from, which `module` reads in place.
    shared_library::link_ptr layer;
    check::checked_module module;
    cc::string_view source_name;
    /// The file the source is: behind the prelude and the library files it reaches, or the prelude's own file when it
    /// is one (`prelude_file_of`).
    i32 program = 0;
    /// Parallel to the files between the prelude and the program: the name of each library file checked.
    cc::vector<cc::string_view> library_names;
    /// The names of the library files the program reaches through `use`, which an edit of any of them changes it for.
    /// `library_names` unless the compile continued from a layer of the whole library, which checks every file.
    cc::vector<cc::string_view> reached_library_names;
    /// The modules those files are of, each once, and then the program's own where it names one.
    cc::vector<cc::string> reached_modules;
    /// Every error of every phase, one formatted diagnostic per line and its notes under it; empty when there is none.
    /// A diagnostic a test's `@expect` names is in neither this nor `warnings`, and neither is one of `entry_diagnostics`.
    cc::string errors;
    /// The warnings, one entry each, formatted the same way but without the line end after its last line.
    cc::vector<cc::string> warnings;

    /// A diagnostic judged of the inlined bodies of some entry points alone, which a compile of another one leaves out
    /// (CHK-402).
    struct entry_diagnostic
    {
        /// Their functions.
        cc::vector<check::symbol_id> entry_points;
        bool is_warning = false;
        /// Formatted as an entry of `warnings` is, or as a line of `errors`.
        cc::string text;
    };
    cc::vector<entry_diagnostic> entry_diagnostics;

    /// `errors`, and the errors of the entry point of function `function`; of every entry point where it is `none`.
    [[nodiscard]] cc::string errors_of(check::symbol_id function) const
    {
        auto result = errors;
        for (auto const& d : entry_diagnostics)
            if (!d.is_warning && (function == check::symbol_id::none || d.entry_points.values().contains(function)))
                result += d.text;
        return result;
    }

    /// `warnings`, and the warnings of the entry point of function `function`; of every entry point where it is `none`.
    [[nodiscard]] cc::vector<cc::string> warnings_of(check::symbol_id function) const
    {
        auto result = warnings;
        for (auto const& d : entry_diagnostics)
            if (d.is_warning && (function == check::symbol_id::none || d.entry_points.values().contains(function)))
                result.push_back(d.text);
        return result;
    }

    /// The expectation of the source's own entry point `name`, which is never built (CHK-403); null where it has none.
    [[nodiscard]] check::entry_expectation const* expectation_of(cc::string_view name) const
    {
        for (auto const& x : module.entry_expectations)
            if (module.at(x.function).name == name && module.at(x.function).file == program)
                return &x;
        return nullptr;
    }

    /// The source's file; behind the prelude it is the last one, and a file of the prelude stands in its own place.
    [[nodiscard]] i32 program_file() const { return program; }

    /// What a diagnostic calls file `file`.
    [[nodiscard]] cc::string_view name_of(isize file) const
    {
        if (file == program)
            return source_name;
        if (file < prelude.size())
            return prelude[file].name;
        auto const library = file - prelude.size();
        return library < library_names.size() ? library_names[library] : source_name;
    }
};

/// `d` and its notes, one line each: `cube.sgl:12:5: error: unknown-name: foo`.
[[nodiscard]] cc::string format_located(front_end const& front, check::located_diagnostic const& d);

/// The files of `front` as the check pass takes them, prelude first, which is what a test run quotes.
[[nodiscard]] cc::vector<check::module_file> module_files_of(front_end const& front);

/// The names of the options `e` reaches, in declaration order (CHK-355).
[[nodiscard]] cc::vector<cc::string> option_names_of(check::checked_module const& m, check::flat_entry_point const& e);

/// Parses, builds and checks `source` behind the prelude and the modules of `library` it reaches, or as the prelude's
/// file where `source_name` names one.
/// In the second case the file behind the prelude is empty, and the library is not read.
/// A source with errors still yields a module, whose `errors` say why nothing should be read from it.
/// Only the reached library files' parse and AST diagnostics are reported, since only those were checked.
/// `options` are the values the compile gives the source's options (CHK-354), and `target` what it writes for (CHK-426).
/// `built_entry_points` are the program's entry points to build, as `check::check` takes them; empty builds every one.
[[nodiscard]] front_end run_front_end(cc::string_view source,
                                      cc::string_view source_name,
                                      cc::span<library_file const> library = {},
                                      cc::span<check::option_value const> options = {},
                                      check::compile_target const& target = {},
                                      cc::span<cc::string_view const> built_entry_points = {});
} // namespace sgl::driver::impl
