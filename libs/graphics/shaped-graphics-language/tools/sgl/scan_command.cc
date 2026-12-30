#include "module_dirs.hh"

#include <clean-core/string/print.hh>
#include <nexus/args/ambient.hh>
#include <nexus/args/args.hh>
#include <nexus/test.hh>

namespace
{
// 0 = every manifest is as the module directories say; 1 = bad usage or an IO error.
constexpr int exit_ok = 0;
constexpr int exit_usage = 1;
} // namespace

// `sgl scan`: one manifest per module of the module directories, for a build that compiles one shader per step.
// A build runs it every time, before its shaders, and declares the manifests as its outputs.
// libs/graphics/shaped-graphics-language/docs/architecture.md, "The tool", says why.
COMMAND("scan")
{
    auto out_dir = cc::string();
    auto module_dirs = cc::vector<cc::string>();
    auto args = nx::args({.name = "sgl scan",
                          .description = "Writes one manifest per module, listing the files it is made of, and leaves "
                                         "one that is unchanged alone. A build's shader steps depend on the manifests "
                                         "of the modules they reach, so a file added to one builds them again."});
    args.arg({"module-dir"}, module_dirs,
             {.desc = "a directory whose .sgl files are scanned, not its subdirectories'; repeat for each",
              .metavar = "DIR"});
    args.arg({"out"}, out_dir,
             {.desc = "the directory the manifests are in; a manifest there whose module is gone is deleted",
              .metavar = "DIR",
              .required = true});
    if (auto const r = args.parse(nx::test_args()); r.should_exit())
        return r.exit_code();

    auto const library = sgl_tool::read_module_dirs(module_dirs);
    if (library.has_error())
    {
        cc::eprintln("sgl scan: {}", library.error());
        return exit_usage;
    }
    auto const written = sgl_tool::write_module_manifests(out_dir, library.value());
    if (written.has_error())
    {
        cc::eprintln("sgl scan: {}", written.error());
        return exit_usage;
    }
    auto const& w = written.value();
    cc::println("sgl scan: {} modules, {} manifests written, {} deleted", w.modules, w.changed, w.removed);
    return exit_ok;
}
