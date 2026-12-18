#pragma once

#include <clean-core/bytes/hash128.hh>
#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/error/optional.hh>
#include <clean-core/string/string.hh>
#include <clean-core/string/string_view.hh>
#include <shaped-graphics-language/driver/link.hh>

/// One file a compile depended on.
struct sgl::dependency
{
    cc::string path;
    /// `content_hash` of the bytes the compile read, so a file edited while it ran is seen as changed after it.
    /// None for a module's manifest, which no compile reads: the host hashes that file itself, before it compiles.
    cc::optional<cc::hash128> hash;
};

/// What one compile depended on, for a build that learns a step's inputs from the step itself, and for a cache that
/// answers a step whose inputs' times changed and whose bytes did not.
///
/// A cache keeps, under `request_hash`, the dependencies of the compile made last and what it made.
/// That result stands for a later compile of the same request while every dependency still hashes as it did, the
/// manifests included, and the library need not be read to find out.
/// A compile that failed has no dependencies, so nothing of it is kept.
///
/// The compiler itself is in `request_hash` by its sources (`compiler_fingerprint`), not by its toolchain or flags.
/// A build declares the compiler's binary as an input of its step, and the arguments the step runs with.
namespace sgl
{
/// The files an edit of which changes `compiled`, what `compile_to_text(request)` made: its source, the library files it
/// reached, and the manifest in `manifest_dir` of each module it reached (`module_manifest_name`).
///
/// A file SGL ships has no path, so it is left out; the compiler holds it.
/// An empty `manifest_dir` names no manifest, and a file that joins a reached module is then not seen.
/// A source with a `module` line reaches its own module, so its directory is one `sgl scan` was given.
[[nodiscard]] cc::vector<dependency> dependencies_of(emitted_source const& compiled,
                                                     text_request const& request,
                                                     cc::string_view manifest_dir);

/// The same for any entry of a link group: an entry's numbers come from every entry of its group (LINK-3), so each
/// depends on what they all reach.
[[nodiscard]] cc::vector<dependency> dependencies_of(link_result const& linked,
                                                     link_request const& request,
                                                     cc::string_view manifest_dir);

/// Hashes what a compile is asked for: this compiler, the source and its name, and every field but the library.
/// The library files it reads are its dependencies, known once it ran.
/// Two requests that differ in anything else hash apart, the order of their options included.
[[nodiscard]] cc::hash128 request_hash(text_request const& request);

/// The same for `sgl::link(request)` and then `emit(entry, t, options)`.
/// The sources of the group's entries are files of the library, so they too are dependencies and not in the hash.
[[nodiscard]] cc::hash128 request_hash(link_request const& request,
                                       isize entry,
                                       emit::target t,
                                       link_emit_options const& options = {});

/// The hash of a file's bytes as they are, line ends included.
/// It and `request_hash` are stable across processes and platforms of one byte order.
[[nodiscard]] cc::hash128 content_hash(cc::string_view bytes);

/// A depfile as gcc writes one and ninja and make read it: `output` depends on each of `inputs`, one per line.
/// An input given twice is written once, so the inputs of several compiles behind one output are simply joined.
/// `output` is spelled as the build names it, since ninja compares the two.
[[nodiscard]] cc::string depfile_text(cc::string_view output, cc::span<dependency const> inputs);
} // namespace sgl
