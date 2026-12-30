#pragma once

#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/string/string.hh>
#include <clean-core/string/string_view.hh>
#include <shaped-graphics-language/fwd.hh>

/// The files one module of a library is made of, as a small file a build system watches.
///
/// A build that compiles one shader per step depends on the files the compile reached.
/// That misses a file that joins a reached module later, since no step knew of it.
/// So a step also depends on the manifest of each module it reached, the program's own module among them.
/// Its text changes exactly when a file joins or leaves the module, or their order does, and never for an edit inside one.
/// A build writes the manifests before its shaders and leaves one whose text is unchanged alone, which `sgl scan` does.
struct sgl::module_manifest
{
    /// The module's whole name, `sv.scene` for a dotted one.
    cc::string module;
    /// `module_manifest_name(module)`.
    cc::string file_name;
    /// `module <name>` and then `file <name>` per file, in the library's order, which numbers a module's callables.
    cc::string text;
};

namespace sgl
{
/// One manifest per module the files of `library` declare (CHK-346), by module name.
/// A module SGL ships (CHK-523) has one too where no file declares it, listing none, since a file may join it later.
/// A file without a `module` line is in none.
[[nodiscard]] cc::vector<module_manifest> module_manifests(cc::span<library_file const> library);

/// The file name of `module`'s manifest: `sgl-module.sv.scene.manifest`.
/// Two modules never share one, on a filesystem that ignores case either: `View` is `sgl-module.-view.manifest`.
[[nodiscard]] cc::string module_manifest_name(cc::string_view module);

/// Whether `file_name` is one `module_manifest_name` gives, so a manifest whose module is gone can be deleted.
[[nodiscard]] bool is_module_manifest_name(cc::string_view file_name);
} // namespace sgl
