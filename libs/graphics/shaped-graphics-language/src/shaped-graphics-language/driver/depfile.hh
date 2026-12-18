#pragma once

#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/string/string.hh>
#include <clean-core/string/string_view.hh>
#include <shaped-graphics-language/fwd.hh>

/// What one compile depended on, for a build system that learns a step's inputs from the step itself.
/// The build still declares what no compile can name: the compiler's own binary, and the arguments the step runs with.
namespace sgl
{
/// The paths an edit of which changes what `compiled` is: its source, the library files it reached, and the manifest in
/// `manifest_dir` of each module it reached (`module_manifest_name`).
///
/// `library` is what the compile was given: a file it reached that is not in it is one SGL ships, which has no path.
/// An empty `manifest_dir` names no manifest, and a file that joins a reached module is then not seen.
/// A source with a `module` line reaches its own module, so its directory is one `sgl scan` was given.
[[nodiscard]] cc::vector<cc::string> dependencies_of(emitted_source const& compiled,
                                                     cc::string_view source_name,
                                                     cc::span<library_file const> library,
                                                     cc::string_view manifest_dir);

/// A depfile as gcc writes one and ninja and make read it: `output` depends on each of `inputs`, one per line.
/// An input given twice is written once, so the inputs of several compiles behind one output are simply joined.
/// `output` is spelled as the build names it, since ninja compares the two.
[[nodiscard]] cc::string depfile_text(cc::string_view output, cc::span<cc::string const> inputs);
} // namespace sgl
