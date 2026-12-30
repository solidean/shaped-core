#include <clean-core/common/log.hh>
#include <clean-core/common/time.hh>
#include <clean-core/common/utility.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/platform/module_table.hh>
#include <clean-core/platform/stack_capture.hh>
#include <clean-core/platform/symbolize.hh>
#include <clean-core/record/value.hh>
#include <clean-core/string/string.hh>
#include <nexus/test.hh>

using namespace cc::primitive_defines;

// No exclusion tag, because clean-core already funnels every DbgHelp call through one process-global mutex.
// On Windows, symbolization IS DbgHelp, which is single-threaded, so two tests symbolizing at once queue on that lock.
// The one wall-clock assertion below is sized to survive that queue.

// Symbolization is the half of a stack capture that costs money, so what is asserted here is that it resolves what it
// should, admits what it cannot, and answers the same question twice the same way.
//
// Nothing here asserts an exact name: an optimized build inlines, and which frame carries which name is the
// optimizer's business, not a contract.

namespace
{
/// A function distinctive enough to look for by name, and kept out of line so it has a frame to be found in.
///
/// **`CC_DONT_INLINE` alone does not buy a frame.** It stops the body being inlined, and a function whose body is
/// nothing but a forwarded call can still be TAIL-CALLED away: MSVC on arm64 did exactly that to the earlier
/// `return cc::capture_stack(out).count`, since the count is already the register the callee returns in.
/// The symbol still resolved, so the test's own guard saw nothing wrong — the frame simply was not on the stack, and
/// the walk's frame 0 was this function's caller.
/// Capturing through a local and copying out is what forces a frame: the buffer has to outlive the call.
CC_DONT_INLINE isize capture_here_for_symbolize_test(cc::span<void*> out)
{
    void* local[64] = {};

    auto const r = cc::capture_stack(cc::span<void*>(local, cc::min(out.size(), isize(64))));
    for (isize i = 0; i < r.count; ++i)
        out[i] = local[i];

    return r.count;
}

/// Whether this BUILD has names at all.
///
/// Not a platform question: a release preset can ship without debug info, and then resolving nothing is the correct
/// answer rather than a failure.
/// Taking a known function's address answers it without needing a stack at all.
/// Its own name is the answer, not any name: without debug info DbgHelp names an internal function by the nearest
/// public symbol before it, which has a function and is wrong.
[[nodiscard]] bool build_has_symbols()
{
    if (!cc::symbolizer::is_available())
        return false;

    cc::symbolizer sym;
    return sym.resolve(reinterpret_cast<void const*>(&capture_here_for_symbolize_test))
        .function.contains("capture_here_for_symbolize_test");
}

/// The same question for line info, which a build can lack while still having names.
[[nodiscard]] bool build_has_line_info()
{
    if (!cc::symbolizer::is_available())
        return false;

    cc::symbolizer sym;
    return sym.resolve(reinterpret_cast<void const*>(&capture_here_for_symbolize_test)).has_line();
}
} // namespace

TEST("symbolize - every address renders as something, resolved or not")
{
    if (!cc::stack_capture_available())
        SKIP("no stack walking on this platform");

    void* frames[32] = {};
    auto const count = capture_here_for_symbolize_test(cc::span<void*>(frames, 32));
    REQUIRE(count > 0);

    cc::symbolizer sym;

    // The contract that holds in every build, symbols or not: a frame renders as SOMETHING a reader can act on — a
    // name, a module and an offset, or an honest <unknown>.
    for (isize i = 0; i < count; ++i)
        CHECK(!sym.resolve(frames[i]).to_string().empty());
}

TEST("symbolize - a captured frame resolves to a function name")
{
    if (!build_has_symbols() || !cc::stack_capture_available())
        SKIP("this build has no symbols");

    void* frames[32] = {};
    auto const count = capture_here_for_symbolize_test(cc::span<void*>(frames, 32));
    REQUIRE(count > 0);

    cc::symbolizer sym;

    auto resolved = 0;
    for (isize i = 0; i < count; ++i)
        if (sym.resolve(frames[i]).has_function())
            ++resolved;

    CHECK(resolved > 0);
}

TEST("symbolize - a captured frame resolves to a source location")
{
    if (!build_has_line_info() || !cc::stack_capture_available())
        SKIP("this build has no line info");

    void* frames[32] = {};
    auto const count = capture_here_for_symbolize_test(cc::span<void*>(frames, 32));
    REQUIRE(count > 0);

    cc::symbolizer sym;

    auto with_line = 0;
    for (isize i = 0; i < count; ++i)
        if (sym.resolve(frames[i]).has_line())
            ++with_line;

    CHECK(with_line > 0);
}

TEST("symbolize - this test's own name is in its own stack", nx::config::recorded)
{
    if (!build_has_symbols() || !cc::stack_capture_available())
        SKIP("this build has no symbols");

    void* frames[32] = {};
    auto const count = capture_here_for_symbolize_test(cc::span<void*>(frames, 32));
    REQUIRE(count > 0);

    cc::symbolizer sym;

    // Recorded, not just asserted.
    // A walk that comes back without the helper is a claim about frames nobody can see from the check alone, and this
    // has failed on arm64 CI — a machine no one attaches a debugger to.
    // `nx::config::recorded` means a failure writes the whole stream to `test-recording-*.ccrec` beside the JUnit XML,
    // and CI uploads it, so the next red run explains itself instead of needing another guess.
    //
    // It paid off: a Windows x64 failure under `dev.py check`'s parallel load left a recording showing every frame
    // walked and resolved, and only frame 0 — this helper's own — naming a function from another translation unit.
    // That was `cc::symbolizer` taking no lock around DbgHelp, which is documented single-threaded, while the sibling
    // symbolize tests resolved concurrently.
    // symbolize.cc now serializes every DbgHelp call, so a red run here is no longer explained by that race.
    CC_RECORD("frames_walked", count);
    CC_RECORD("helper_address", reinterpret_cast<void const*>(&capture_here_for_symbolize_test));

    // The helper is CC_DONT_INLINE, so it has a frame, and its name is unusual enough that finding it proves the
    // resolution is real rather than plausible-looking.
    auto found = false;
    for (isize i = 0; i < count; ++i)
    {
        auto const& info = sym.resolve(frames[i]);
        CC_LOG_INFO("frame {}: {} -> {}", i, frames[i], info.to_string());

        if (info.function.contains("capture_here_for_symbolize_test"))
            found = true;
    }

    CHECK(found);
}

TEST("symbolize - an address in no module resolves to nothing, and says so")
{
    if (!cc::symbolizer::is_available())
        SKIP("no symbolization on this platform");

    cc::symbolizer sym;

    // Admitting ignorance is the whole contract: a confident wrong name is worse than a hex address.
    auto const& info = sym.resolve(reinterpret_cast<void*>(u64(0x1234)));
    CHECK(!info.has_function());
    CHECK(!info.has_line());
    CHECK(info.to_string() == "<unknown>");
}

TEST("symbolize - the same address answers the same way, from the cache")
{
    if (!cc::stack_capture_available())
        SKIP("no stack walking on this platform");

    void* frames[32] = {};
    auto const count = capture_here_for_symbolize_test(cc::span<void*>(frames, 32));
    REQUIRE(count > 0);

    cc::symbolizer sym;
    CHECK(sym.cached_count() == 0);

    auto const first = sym.resolve(frames[0]).to_string();
    CHECK(sym.cached_count() == 1);

    // The cache is the point rather than an optimization: a sampled profile is thousands of hits on a few addresses,
    // and each miss is a debug-info lookup.
    auto const second = sym.resolve(frames[0]).to_string();
    CHECK(sym.cached_count() == 1);
    CHECK(first == second);
}

TEST("symbolize - a rendering always says something")
{
    cc::symbol_info info;
    CHECK(info.to_string() == "<unknown>");

    info.module = "app.exe";
    info.module_offset = 0x1234;
    CHECK(info.to_string() == "app.exe+0x1234"); // no symbols, but still findable in a disassembly

    info.function = "render_frame";
    info.displacement = 0x20;
    CHECK(info.to_string() == "render_frame+0x20");

    info.file = "renderer.cc";
    info.line = 42;
    CHECK(info.to_string() == "render_frame at renderer.cc:42");
}

TEST("module table - this process's modules are enumerable and contain its own code")
{
    if (!cc::module_enumeration_available())
        SKIP("no module enumeration on this platform");

    auto const modules = cc::enumerate_loaded_modules();
    REQUIRE(!modules.empty());

    // The address of our own function must fall inside one of them, or the table does not describe this process.
    auto const self = reinterpret_cast<u64>(&capture_here_for_symbolize_test);
    auto found = false;
    for (auto const& m : modules)
        if (m.contains(self))
        {
            found = true;
            CHECK(!m.path.empty());
            CHECK(!m.name().empty());
            CHECK(m.name().size() < m.path.size() + 1); // a name, not the install directory
            CHECK(!m.identity.empty());                 // a build this exact, not merely this path
        }

    CHECK(found);
}

TEST("symbolize - a recorded module table resolves addresses this process did not produce")
{
    if (!cc::symbolizer::is_available() || !cc::module_enumeration_available() || !cc::stack_capture_available())
        SKIP("no symbolization or no module enumeration on this platform");

    void* frames[32] = {};
    auto const count = capture_here_for_symbolize_test(cc::span<void*>(frames, 32));
    REQUIRE(count > 0);

    // Standing in for a recording that travelled: the SAME addresses, resolved only through the recorded table rather
    // than through whatever this process happens to have loaded.
    // It is the same modules here for want of a second machine, but the path is the foreign one — its own session,
    // loaded at the recorded bases, never consulting this process.
    auto const modules = cc::enumerate_loaded_modules();
    cc::symbolizer foreign(modules);
    CHECK(foreign.is_foreign());

    cc::symbolizer local;
    CHECK(!local.is_foreign());

    auto agreed = 0;
    auto placed_alike = 0;
    auto with_module = 0;
    for (isize i = 0; i < count; ++i)
    {
        auto const& f = foreign.resolve(frames[i]);
        auto const& l = local.resolve(frames[i]);

        if (!f.module.empty())
            ++with_module;
        if (f.has_function() && f.function == l.function)
            ++agreed;
        if (!f.module.empty() && f.module == l.module && f.module_offset == l.module_offset)
            ++placed_alike;
    }

    // A module for every frame comes from the TABLE alone, so it holds even where no debug info could be loaded.
    CHECK(with_module == count);
    // and the table puts each frame where this process's own lookup does, which is what an offline resolve is keyed on
    CHECK(placed_alike == count);

#if !defined(__APPLE__) // macOS resolves a foreign table to modules alone: dladdr knows only this process's images
    if (build_has_symbols())
        CHECK(agreed > 0); // and where there are symbols, the two sessions say the same thing
#endif
}

// Alone, since it times its own resolve, which waits on the lock every other symbolize test holds.
TEST("symbolize - a module table with no usable binaries still names the module", exclusive())
{
    if (!cc::symbolizer::is_available())
        SKIP("no symbolization on this platform");

    // A recording from a machine whose binaries are not here: the paths resolve to nothing, and the table is all a
    // reader has.
    // Degrading to `module+offset` is the difference between a frame you can look up and a bare address.
    //
    // The drive must be one every machine has, and not one a developer might have mapped.
    // What this pins is a path that is REACHABLE and absent; the unreachable case is its own test below.
    cc::loaded_module const invented = {
        .base = 0x4000'0000,
        .size = 0x1000,
        .path = "C:/nowhere/ghost.exe",
        .identity = "DEADBEEF1000",
    };

    auto const t0 = cc::current_time_steady_secs();

    cc::symbolizer sym(cc::span<cc::loaded_module const>(&invented, 1));

    auto const& info = sym.resolve(reinterpret_cast<void const*>(u64(0x4000'0123)));
    CHECK(!info.has_function());
    CHECK(info.module == "ghost.exe");
    CHECK(info.module_offset == 0x123);
    CHECK(info.to_string() == "ghost.exe+0x123");

    // An absent image costs nothing to look for, wherever the process runs.
    // Registered, DbgHelp walked the working directory for it at the first resolve: 10 s from a checkout holding its
    // agents' worktrees, while holding the lock every other symbolize test queues on.
    // The bound is far above what the work needs and far below what one such walk costs.
    auto const seconds = cc::current_time_steady_secs() - t0;
    CHECK(seconds < 1.0);
}

TEST("symbolize - a module on an unreachable path resolves without waiting for the network")
{
    if (!cc::symbolizer::is_available())
        SKIP("no symbolization on this platform");

    // A UNC path to a host that does not answer, which is the shape a foreign table takes whenever the recording
    // came from a machine whose shares are not reachable from this one.
    //
    // The debug-info library loads a module's image lazily, inside the FIRST resolve rather than at load time, so
    // registering such a module costs a network timeout per address — tens of seconds each — instead of failing.
    // Not registering it loses nothing: the module table below already names the frame.
    //
    // This is a wall-clock assertion, which is worth the fragility only because the bug IS the wall clock: the
    // behaviour is identical either way and the cost is the whole difference.
    // The bound is deliberately far above what the work needs (microseconds) and far below what the timeouts cost.
    //
    // Only the DEFAULT is pinned here.
    // `symbolize_options::load_remote_images` opts back into opening these, and exercising it means waiting out
    // exactly the timeout it exists to allow — so no test does.
    cc::loaded_module const unreachable = {
        .base = 0x5000'0000,
        .size = 0x1000,
        .path = "\\\\192.0.2.1\\share\\ghost.exe", // 192.0.2.0/24 is reserved for documentation, so nothing answers
        .identity = "DEADBEEF2000",
    };

    auto const t0 = cc::current_time_steady_secs();

    cc::symbolizer sym(cc::span<cc::loaded_module const>(&unreachable, 1));
    for (auto i = 0; i < 8; ++i)
    {
        auto const& info = sym.resolve(reinterpret_cast<void const*>(u64(0x5000'0000) + u64(i)));
        CHECK(info.module == "ghost.exe");
        CHECK(info.module_offset == u64(i));
    }

    // Ten seconds leaves room to queue behind another test's symbol load on the DbgHelp lock, and eight network timeouts
    // would still take minutes.
    auto const seconds = cc::current_time_steady_secs() - t0;
    CHECK(seconds < 10.0);
}
