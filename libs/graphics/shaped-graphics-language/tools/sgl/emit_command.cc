#include "files.hh"
#include "module_dirs.hh"

#include <clean-core/string/format.hh>
#include <clean-core/string/print.hh>
#include <nexus/args/ambient.hh>
#include <nexus/args/args.hh>
#include <nexus/test.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>
#include <shaped-graphics-language/driver/dependencies.hh>
#include <shaped-graphics-language/driver/module_manifest.hh>
#include <shaped-graphics-language/emit/emit.hh>

using namespace cc::primitive_defines;

namespace
{
// 0 = the text was printed, its warnings on stderr; 1 = bad usage or an IO error; 2 = the source has errors, which were printed.
constexpr int exit_ok = 0;
constexpr int exit_usage = 1;
constexpr int exit_errors = 2;
} // namespace

// `sgl emit`: one entry point of one source file as the text a graphics API compiles.
COMMAND("emit")
{
    auto path = cc::string();
    auto entry = cc::string();
    auto target_name = cc::string("hlsl-dx12");
    auto run_tests = false;
    auto line_directives = false;
    auto debug_info_name = cc::string("none");
    auto diagnostics = false;
    auto software_trace = false;
    auto undefined = cc::string("none");
    auto weaken_float = false;
    auto device_feature_names = cc::vector<cc::string>();
    auto option_arguments = cc::vector<cc::string>();
    auto module_dirs = cc::vector<cc::string>();
    auto mesh_name = cc::string("native");
    auto polyfill_vertex = cc::string();
    auto polyfill_control = cc::string();
    auto polyfill_task = cc::string();
    auto float_floor_name = cc::string("fast");
    auto args = nx::args({.name = "sgl emit",
                          .description = "Compiles one entry point of an SGL file and prints the target text, with its "
                                         "warnings on stderr, or the diagnostics that kept it from being written."});
    args.positional("FILE", path, {.desc = "the SGL source"});
    args.arg({"entry"}, entry, {.desc = "the entry point, by name", .metavar = "NAME", .required = true});
    args.arg({"target"}, target_name, {.desc = "hlsl-dx12, hlsl-vulkan, wgsl, msl, spirv or dxil", .metavar = "TARGET"});
    auto spirv_path = cc::string();
    args.arg({"spirv"}, spirv_path, {.desc = "where --target spirv writes the module", .metavar = "FILE"});
    auto dxil_path = cc::string();
    args.arg({"dxil"}, dxil_path, {.desc = "where --target dxil writes the container", .metavar = "FILE"});
    args.arg({"run-tests"}, run_tests, {.desc = "run the file's tests first, and write nothing where one fails"});
    args.arg({"line-directives"}, line_directives,
             {.desc = "write `#line` into HLSL and MSL, as a host's compile does, naming the SGL line of each "
                      "statement"});
    args.arg({"debug-info"}, debug_info_name,
             {.desc = "what --target spirv or dxil writes of the source, for a debugger: none, lines (each operation's "
                      "line) or full (its variables too)",
              .metavar = "LEVEL"});
    args.arg({"diagnostics"}, diagnostics,
             {.desc = "write print and assert into sg's debug buffer, as a dev build does"});
    args.arg({"software-trace"}, software_trace,
             {.desc = "write an inline trace as its emulated walk on HLSL too, as a package's SOFTWARE_TRACE does"});
    args.arg({"undefined"}, undefined,
             {.desc = "what an integer division by zero or an array index outside the array does: none, abort, or "
                      "report, which prints it with --diagnostics",
              .metavar = "GUARD"});
    args.arg({"weaken-float"}, weaken_float,
             {.desc = "compile an entry point whose @float WGSL cannot keep at .fast, with a warning, as a host that "
                      "allows it on WebGPU does"});
    args.arg({"float-floor"}, float_floor_name,
             {.desc = "the least float guarantee the entry point compiles at, as if it stated it: fast, specials, "
                      "precise or ieee",
              .metavar = "LEVEL"});
    args.arg({"device-feature"}, device_feature_names,
             {.desc = "a feature the device has, which `has` answers and slib passes for every one a context has, "
                      "`--device-feature float_atomic_add`; repeat for each",
              .metavar = "FEATURE"});
    args.arg(
        {"option"}, option_arguments,
        {.desc = "give an option of the source a value, `--option tile=16`; repeat for each", .metavar = "NAME=VALUE"});
    args.arg({"module-dir"}, module_dirs,
             {.desc = "a directory whose .sgl files are modules the file may use", .metavar = "DIR"});
    args.arg({"mesh"}, mesh_name,
             {.desc = "a mesh, task, geometry or tessellation entry point as itself, or as the compute or the vertex "
                      "half of its polyfill, or the scan between a task and a mesh stage, or the compute half an "
                      "indirect draw launches, and a pixel entry point as the one after the vertex half: native, "
                      "compute, scan, launched or vertex",
              .metavar = "FORM"});
    args.arg({"task"}, polyfill_task,
             {.desc = "the task stage that launches a mesh entry point's compute half or scan, its pipeline's",
              .metavar = "NAME"});
    args.arg({"vertex"}, polyfill_vertex,
             {.desc = "the vertex stage a geometry or tessellation control entry point's compute half runs, its "
                      "pipeline's",
              .metavar = "NAME"});
    args.arg({"control"}, polyfill_control,
             {.desc = "the control stage a tessellation evaluation entry point's compute half reads, its pipeline's",
              .metavar = "NAME"});
    auto depfile_path = cc::string();
    args.arg({"depfile"}, depfile_path,
             {.desc = "write what the output depends on here, as gcc -MD does: the source, the library files it "
                      "reached "
                      "and, with --manifest-dir, their modules' manifests",
              .metavar = "FILE"});
    auto depfile_target = cc::string();
    args.arg({"depfile-target"}, depfile_target,
             {.desc = "the output the depfile names, as the build spells it; the --spirv or --dxil file by default",
              .metavar = "NAME"});
    auto manifest_dir = cc::string();
    args.arg({"manifest-dir"}, manifest_dir,
             {.desc = "where `sgl scan` wrote the manifests of the module directories", .metavar = "DIR"});
    if (auto const r = args.parse(nx::test_args()); r.should_exit())
        return r.exit_code();
    auto const library = sgl_tool::read_module_dirs(module_dirs);
    if (library.has_error())
    {
        cc::eprintln("sgl emit: {}", library.error());
        return exit_usage;
    }

    auto target = sgl::emit::target::hlsl_dx12;
    // SPIR-V is vulkan's, written by SGL's own layer rather than by DXC from the text
    auto const is_spirv = target_name == "spirv";
    if (is_spirv)
        target_name = "hlsl-vulkan";
    // and DXIL dx12's
    auto const is_dxil = target_name == "dxil";
    if (is_dxil)
        target_name = "hlsl-dx12";
    auto is_known = false;
    for (auto const t : sgl::emit::all_targets())
        if (sgl::emit::to_string(t) == target_name)
        {
            target = t;
            is_known = true;
        }
    if (!is_known)
    {
        cc::eprintln("sgl emit: unknown target '{}' (one of hlsl-dx12, hlsl-vulkan, wgsl, msl)", target_name);
        return exit_usage;
    }

    auto guards_undefined = sgl::check::undefined_guard::none;
    if (undefined == "abort")
        guards_undefined = sgl::check::undefined_guard::abort;
    else if (undefined == "report")
        guards_undefined = sgl::check::undefined_guard::report;
    else if (undefined == "define")
        guards_undefined = sgl::check::undefined_guard::define;
    else if (undefined != "none")
    {
        cc::eprintln("sgl emit: unknown --undefined '{}' (one of none, abort, report, define)", undefined);
        return exit_usage;
    }

    auto float_floor = sgl::check::float_level::fast;
    if (float_floor_name == "specials")
        float_floor = sgl::check::float_level::specials;
    else if (float_floor_name == "precise")
        float_floor = sgl::check::float_level::precise;
    else if (float_floor_name == "ieee")
        float_floor = sgl::check::float_level::ieee;
    else if (float_floor_name != "fast")
    {
        cc::eprintln("sgl emit: unknown --float-floor '{}' (one of fast, specials, precise, ieee)", float_floor_name);
        return exit_usage;
    }

    auto mesh = sgl::emit::mesh_form::native;
    auto native_debug_info = sgl::emit::debug_info::none;
    if (debug_info_name == "lines")
        native_debug_info = sgl::emit::debug_info::lines;
    else if (debug_info_name == "full")
        native_debug_info = sgl::emit::debug_info::full;
    else if (debug_info_name != "none")
    {
        cc::eprintln("sgl emit: unknown --debug-info '{}' (one of none, lines, full)", debug_info_name);
        return exit_usage;
    }

    if (mesh_name == "compute")
        mesh = sgl::emit::mesh_form::compute;
    else if (mesh_name == "vertex")
        mesh = sgl::emit::mesh_form::vertex_fetch;
    else if (mesh_name == "scan")
        mesh = sgl::emit::mesh_form::scan;
    else if (mesh_name == "launched")
        mesh = sgl::emit::mesh_form::launched;
    else if (mesh_name == "mesh")
        mesh = sgl::emit::mesh_form::mesh;
    else if (mesh_name != "native")
    {
        cc::eprintln("sgl emit: unknown --mesh '{}' (one of native, compute, scan, launched, vertex, mesh)", mesh_name);
        return exit_usage;
    }

    auto device_features = sgl::check::feature_set();
    for (auto const& name : device_feature_names)
    {
        auto const index = sgl::check::find_feature(name);
        if (index < 0)
        {
            cc::eprintln("sgl emit: unknown feature '{}'", name);
            return exit_usage;
        }
        device_features.set(sgl::check::feature(index));
    }

    auto const options = sgl_tool::parse_options(option_arguments);
    if (options.has_error())
    {
        cc::eprintln("sgl emit: an option is given as `name=value`, and '{}' is not", options.error());
        return exit_usage;
    }

    if (depfile_target.empty())
        depfile_target = is_spirv ? spirv_path : is_dxil ? dxil_path : cc::string();
    if (!depfile_path.empty() && depfile_target.empty())
    {
        cc::eprintln("sgl emit: --depfile needs the output's name, and the text goes to stdout: give --depfile-target");
        return exit_usage;
    }

    auto const source = sgl_tool::read_file(path);
    if (source.has_error())
    {
        cc::eprintln("sgl emit: cannot read {}: {}", path, source.error());
        return exit_usage;
    }

    auto const used_library = sgl_tool::files_but(library.value(), path);
    auto const request = sgl::text_request{
        .source = source.value(),
        .source_name = path,
        .library = used_library,
        .entry_point = entry,
        .target = target,
        .options = options.value(),
        .run_tests = run_tests,
        .line_directives = line_directives,
        .diagnostics = diagnostics,
        .guards_undefined = guards_undefined,
        .software_trace = software_trace,
        .weakens_float = weaken_float,
        .float_floor = float_floor,
        .device_features = device_features,
        .native = is_spirv || is_dxil ? sgl::emit::native_route::require : sgl::emit::native_route::text,
        .native_debug_info = native_debug_info,
        .mesh = mesh,
        .polyfill_vertex = polyfill_vertex,
        .polyfill_control = polyfill_control,
        .polyfill_task = polyfill_task};
    auto const text = sgl::compile_to_text(request);
    if (text.has_error())
    {
        cc::eprint(text.error());
        cc::flush();
        return exit_errors;
    }
    for (auto const& w : text.value().warnings)
        cc::eprintln("{}", w);
    auto const write = [](cc::string_view file, cc::span<byte const> bytes)
    {
        auto const written = sgl_tool::write_bytes(file, bytes);
        if (written.has_error())
            cc::eprintln("sgl emit: cannot write {}: {}", file, written.error());
        return written.has_value();
    };
    auto const& words = text.value().spirv;
    if (is_spirv && !spirv_path.empty()
        && !write(spirv_path, cc::span<byte const>(reinterpret_cast<byte const*>(words.data()), words.size() * 4)))
        return exit_usage;
    if (is_dxil && !dxil_path.empty() && !write(dxil_path, text.value().dxil))
        return exit_usage;
    if (!depfile_path.empty())
    {
        if (!manifest_dir.empty())
            for (auto const& module : text.value().modules)
                // a build would find the missing file changed every time, and never be done
                if (sgl_tool::read_file(cc::format("{}/{}", manifest_dir, sgl::module_manifest_name(module))).has_error())
                {
                    cc::eprintln("sgl emit: {} holds no manifest of module {}: run `sgl scan` over the directories of "
                                 "its files first",
                                 manifest_dir, module);
                    return exit_usage;
                }
        auto const inputs = sgl::dependencies_of(text.value(), request, manifest_dir);
        if (!write(depfile_path, cc::as_bytes(cc::string_view(sgl::depfile_text(depfile_target, inputs)))))
            return exit_usage;
    }
    cc::print(text.value().text);
    cc::flush();
    return exit_ok;
}
