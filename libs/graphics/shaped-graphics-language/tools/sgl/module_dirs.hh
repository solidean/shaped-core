#pragma once

#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/error/result.hh>
#include <clean-core/string/string.hh>
#include <clean-core/string/string_view.hh>
#include <shaped-graphics-language/driver/library_file.hh>

namespace sgl_tool
{
struct module_library;
struct written_manifests;
} // namespace sgl_tool

/// The `.sgl` files of a set of module directories, read, which a compile takes as its library.
/// `files` views `names` and `sources`, so the three move together and are never copied apart.
struct sgl_tool::module_library
{
    cc::vector<cc::string> names;
    cc::vector<cc::string> sources;
    cc::vector<sgl::library_file> files;
};

/// What `write_module_manifests` did to a directory.
struct sgl_tool::written_manifests
{
    /// The modules that have a manifest there now.
    cc::isize modules = 0;
    /// The manifests written, new or with another text.
    cc::isize changed = 0;
    /// The manifests deleted, whose module no file declares any more.
    cc::isize removed = 0;
};

namespace sgl_tool
{
/// Every `.sgl` file directly in each of `dirs`, not in their subdirectories, named by its path as `dirs` spell it.
/// A directory that does not exist or a file that does not read is an error naming it.
[[nodiscard]] cc::result<module_library, cc::string> read_module_dirs(cc::span<cc::string const> dirs);

/// `library`'s files but the one that is the file at `source`, judged by the filesystem rather than by spelling.
/// A source compiled with module directories holding it is a program, and its library copy would declare it twice.
[[nodiscard]] cc::vector<sgl::library_file> files_but(module_library const& library, cc::string_view source);

/// Makes `out_dir` hold the manifest of each module of `library` (`sgl::module_manifests`) and no other manifest.
/// A manifest whose text is already there keeps its file untouched, so a build sees no change; other files stay.
/// The directory is made where it is missing.
[[nodiscard]] cc::result<written_manifests, cc::string> write_module_manifests(cc::string_view out_dir,
                                                                               module_library const& library);
} // namespace sgl_tool
