#pragma once

// What `sgl version` reports: the toolchain's version, and the commit this binary was built from.
// build_commit and build_dirty are defined by a file build_stamp.cmake writes on every build of `sgl`.
namespace sgl_tool
{
/// The version of SGL's toolchain, which the language server reports to an editor too.
inline constexpr char const* version = "0.1";

/// The commit of the checkout `sgl` was built from, abbreviated to 12 hex digits; "unknown" where git could not tell.
extern char const* const build_commit;

/// True when the checkout's tree differed from build_commit at build time, untracked files included.
extern bool const build_dirty;
} // namespace sgl_tool
