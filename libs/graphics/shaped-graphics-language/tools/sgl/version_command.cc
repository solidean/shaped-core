#include "build_stamp.hh"

#include <clean-core/string/print.hh>
#include <nexus/test.hh>

// `sgl version`: one line, `sgl <version> <commit>` with `-dirty` after the commit where the tree had changes.
// A tool that runs an installed sgl compares the commit against a checkout's, so the line's shape is part of the contract.
COMMAND("version")
{
    cc::println("sgl {} {}{}", sgl_tool::version, sgl_tool::build_commit, sgl_tool::build_dirty ? "-dirty" : "");
    return 0;
}
