#include "emit-test-support.hh"

#include <clean-core/common/macros.hh>
#include <clean-core/platform/file_path.hh>
#include <clean-core/streams/file_stream.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>

#include <cstdlib>

using namespace sgl_test;
using sgl::emit::target;

namespace
{
/// A compute stage that unrolls a loop with a `continue`, and keeps a second loop as a loop.
constexpr cc::string_view k_unrolled = "binding io:\n"
                                       "    source: buffer[float]\n"
                                       "    target: mut buffer[float]\n"
                                       "\n"
                                       "@compute(64) fun blur(@thread_id id: int3){io}:\n"
                                       "    let weights = [0.25, 0.5, 0.25]\n"
                                       "    let mut total = 0.0\n"
                                       "    @unroll\n"
                                       "    for i in 0 ..< 3:\n"
                                       "        if i == 1 => continue\n"
                                       "        total += weights[i] * io.source[id.x + i]\n"
                                       "    for j in 0 ..< 3:\n"
                                       "        total += io.source[j]\n"
                                       "    io.target[id.x] = total\n";

cc::string text_of(cc::string_view source, target t)
{
    auto const e = emit_source(source, 0, t);
    CHECK(sgl::emit::dump_errors(e) == "");
    return e.text;
}

/// A compute stage summing `rows` by `columns` values, both loops unrolled.
cc::string grid_source(int rows, int columns)
{
    return cc::format("binding io:\n"
                      "    source: buffer[float]\n"
                      "    target: mut buffer[float]\n"
                      "\n"
                      "@compute(64) fun grid(@thread_id id: int3){{io}}:\n"
                      "    let mut total = 0.0\n"
                      "    @unroll\n"
                      "    for row in 0 ..< {}:\n"
                      "        @unroll\n"
                      "        for column in 0 ..< {}:\n"
                      "            total += io.source[row * 64 + column]\n"
                      "    io.target[id.x] = total\n",
                      rows, columns);
}

/// A compute stage summing `count` values in one unrolled loop.
cc::string row_source(int count)
{
    return cc::format("binding io:\n"
                      "    source: buffer[float]\n"
                      "    target: mut buffer[float]\n"
                      "\n"
                      "@compute(64) fun row(@thread_id id: int3){{io}}:\n"
                      "    let mut total = 0.0\n"
                      "    @unroll\n"
                      "    for i in 0 ..< {}:\n"
                      "        total += io.source[i]\n"
                      "    io.target[id.x] = total\n",
                      count);
}

isize occurrences(cc::string_view text, cc::string_view part)
{
    auto count = isize(0);
    for (auto at = text.find(part); at >= 0; at = text.find(part, at + part.size()))
        ++count;
    return count;
}
} // namespace

TEST("sgl emit - an unrolled for is written as straight-line code with no hint, the same on every target")
{
    // the copy whose index the `continue` skips is a branch on a constant, so nothing of it is left (CHK-356)
    auto const hlsl = text_of(k_unrolled, target::hlsl_dx12);
    CHECK(hlsl.contains("    total = total + weights[0] * io_source[id.x + 0];\n"
                        "    total = total + weights[2] * io_source[id.x + 2];\n"));
    CHECK(!hlsl.contains("weights[1] *"));
    CHECK(!hlsl.contains("[unroll]"));
    // the loop without the attribute stays the one loop of the text
    CHECK(hlsl.contains("for ("));

    for (auto const t : sgl::emit::all_targets())
    {
        auto const text = text_of(k_unrolled, t);
        CHECK(text.contains("weights[2] *"));
        CHECK(!text.contains("weights[i]"));
        // HLSL's hint and MSL's, which WGSL has none of
        CHECK(!text.contains("[unroll]"));
        CHECK(!text.contains("#pragma unroll"));
    }
}

TEST("sgl emit - an unrolled for past 256 copies is a loop, counting a nest's copies together")
{
    for (auto const t : sgl::emit::all_targets())
    {
        // 256 values, and 16 inside 16, are every copy the limit allows
        CHECK(!text_of(row_source(256), t).contains("for ("));
        CHECK(!text_of(grid_source(16, 16), t).contains("for ("));

        // 257 values are one loop, which the warning names
        auto const row = check_sources(read_prelude(), row_source(257));
        CHECK(reports_of(row)
              == "unroll-too-long user:[0 ..< 257] an unrolled for writes its body at most 256 times, and "
                 "this range holds 257, so it is written as a loop\n");
        auto const looped = sgl::emit::emit(row.module, 0, t);
        CHECK(sgl::emit::dump_errors(looped) == "");
        CHECK(occurrences(looped.text, "for (") == 1).dump("text", looped.text);

        // 16 inside 17 would be 272, so the rows unroll and each of the 17 holds the columns as a loop
        auto const grid = check_sources(read_prelude(), grid_source(17, 16));
        CHECK(reports_of(grid)
              == "unroll-too-long user:[0 ..< 16] an unrolled for writes its body at most 256 times, "
                 "counted once per copy of the unrolled loops around it, and this range of 16 inside "
                 "17 copies would write 272, so it is written as a loop\n");
        auto const rows = sgl::emit::emit(grid.module, 0, t);
        CHECK(sgl::emit::dump_errors(rows) == "");
        CHECK(occurrences(rows.text, "for (") == 17).dump("text", rows.text);
    }
}

TEST("sgl emit - an unrolled for whose bound reads the index of an unrolled for written as a loop is a loop too")
{
    constexpr cc::string_view source = "binding io:\n"
                                       "    source: buffer[float]\n"
                                       "    target: mut buffer[float]\n"
                                       "\n"
                                       "@compute(64) fun triangle(@thread_id id: int3){io}:\n"
                                       "    let mut total = 0.0\n"
                                       "    @unroll\n"
                                       "    for row in 0 ..< 300:\n"
                                       "        @unroll\n"
                                       "        for column in 0 ..< row + 1:\n"
                                       "            total += io.source[row * 300 + column]\n"
                                       "    io.target[id.x] = total\n";
    // the two warnings, and no error
    auto const checked = check_sources(read_prelude(), source);
    CHECK(reports_of(checked)
          == "unroll-too-long user:[0 ..< 300] an unrolled for writes its body at most 256 times, and this range holds "
             "300, so it is written as a loop\n"
             "unroll-too-long user:[0 ..< row + 1] an unrolled for runs over a constant range, and this one is no "
             "constant inside the unrolled for over `0 ..< 300`, which is written as a loop, so this one is written as "
             "a loop too\n");
    for (auto const t : sgl::emit::all_targets())
    {
        auto const looped = sgl::emit::emit(checked.module, 0, t);
        CHECK(sgl::emit::dump_errors(looped) == "");
        CHECK(occurrences(looped.text, "for (") == 2).dump("text", looped.text);
    }
}

TEST("sgl emit - an unrolled for of an inlined function names the call it was reached through")
{
    constexpr cc::string_view callee = "fun sum_to(n: int) -> float:\n"
                                       "    let mut total = 0.0\n"
                                       "    @unroll\n"
                                       "    for i in 0 ..< n:\n"
                                       "        total += i as float\n"
                                       "    return total\n"
                                       "\n"
                                       "binding io:\n"
                                       "    target: mut buffer[float]\n"
                                       "\n";
    // a bound its argument leaves no constant
    auto const runtime = check_sources(read_prelude(), cc::format("{}@compute(64) fun cs(@thread_id id: int3){{io}}:\n"
                                                                  "    io.target[id.x] = sum_to(id.x)\n",
                                                                  callee));
    CHECK(reports_of(runtime)
          == "invalid-constant-argument user:[0 ..< n] an unrolled for runs over a constant range: both bounds are int "
             "constants once the function is inlined, such as `0 ..< taps` with `taps` a const\n"
             "  note user:[sum_to(id.x)] reached through this call, whose arguments stand in for its parameters\n");
    // and one its argument makes too long
    auto const wide = check_sources(read_prelude(), cc::format("{}@compute(64) fun cs(@thread_id id: int3){{io}}:\n"
                                                               "    io.target[id.x] = sum_to(300)\n",
                                                               callee));
    CHECK(reports_of(wide)
          == "unroll-too-long user:[0 ..< n] an unrolled for writes its body at most 256 times, and this range holds "
             "300, so it is written as a loop\n"
             "  note user:[sum_to(300)] reached through this call, whose arguments stand in for its parameters\n");
}

TEST("sgl emit - an unrolled index's arithmetic shifted in HLSL is written as an int, which DXC otherwise refuses")
{
    constexpr cc::string_view source = "binding io:\n"
                                       "    target: mut buffer[int]\n"
                                       "\n"
                                       "@compute(64) fun masks(@thread_id id: int3){io}:\n"
                                       "    let n = id.x & 7\n"
                                       "    let mut m = 0\n"
                                       "    @unroll\n"
                                       "    for i in 0 ..< 3:\n"
                                       "        m |= (i + 1) << n\n"
                                       "    io.target[id.x] = m\n";
    auto const hlsl = text_of(source, target::hlsl_dx12);
    // the copy's `i + 1` is a constant, which F1 folds to the literal it is (LEGAL-58)
    CHECK(hlsl.contains("m = m | (int(1) << n);\n")).dump("hlsl", hlsl);
    CHECK(hlsl.contains("m = m | (int(3) << n);\n")).dump("hlsl", hlsl);
    CHECK(!hlsl.contains("(1 << n)")).dump("hlsl", hlsl);
}

TEST("sgl emit - @unroll(false) keeps a loop and writes HLSL's [loop], a hint no other target spells")
{
    // CHK-414, on an exclusive range and on an inclusive one whose last bound is no constant
    auto const source = cc::string("binding io:\n"
                                   "    source: buffer[float]\n"
                                   "    target: mut buffer[float]\n"
                                   "\n"
                                   "@compute(64) fun sum(@thread_id id: int3){io}:\n"
                                   "    let mut total = 0.0\n"
                                   "    @unroll(false)\n"
                                   "    for i in 0 ..< 8:\n"
                                   "        total += io.source[i]\n"
                                   "    @unroll(false)\n"
                                   "    for j in 0 ..= id.x:\n"
                                   "        total += io.source[j]\n"
                                   "    for k in 0 ..< 2:\n"
                                   "        total += io.source[k]\n"
                                   "    io.target[id.x] = total\n");
    auto const hlsl = text_of(source, target::hlsl_dx12);
    auto hints = cc::string(hlsl);
    CHECK(hints.replace_all("[loop]", "") == 2).dump("hlsl", hlsl);
    CHECK(hlsl.contains("[loop]\n    for (int i = 0; i < 8; ++i)")).dump("hlsl", hlsl);
    for (auto const t : {target::wgsl, target::msl})
    {
        auto const text = text_of(source, t);
        CHECK(!text.contains("[loop]")).dump("text", text);
        CHECK(text.contains("for")).dump("text", text);
    }
}

namespace
{
/// One entry point per form of `@unroll` a loop may carry, alone and nested, with the exits a loop may take.
constexpr cc::string_view k_hinted = "binding io:\n"
                                     "    source: buffer[float]\n"
                                     "    target: mut buffer[float]\n"
                                     "\n"
                                     "@compute(64) fun kept(@thread_id id: int3){io}:\n"
                                     "    let mut total = 0.0\n"
                                     "    @unroll(false)\n"
                                     "    for i in 0 ..< id.x:\n"
                                     "        total += io.source[i]\n"
                                     "    for k in 0 ..< id.y:\n"
                                     "        total += io.source[k] * 2.0\n"
                                     "    io.target[id.x] = total\n"
                                     "\n"
                                     "@compute(64) fun inclusive(@thread_id id: int3){io}:\n"
                                     "    let mut total = 0.0\n"
                                     "    @unroll(false)\n"
                                     "    for i in 0 ..= id.x:\n"
                                     "        total += io.source[i]\n"
                                     "    io.target[id.x] = total\n"
                                     "\n"
                                     "@compute(64) fun outer(@thread_id id: int3){io}:\n"
                                     "    let mut total = 0.0\n"
                                     "    @unroll(false)\n"
                                     "    for i in 0 ..< id.x:\n"
                                     "        for j in 0 ..< id.y:\n"
                                     "            if io.source[j] > 4.0 => break\n"
                                     "            if io.source[j] < 0.0 => continue\n"
                                     "            total += io.source[i * 8 + j]\n"
                                     "        if total > 100.0 => break\n"
                                     "    io.target[id.x] = total\n"
                                     "\n"
                                     "@compute(64) fun inner(@thread_id id: int3){io}:\n"
                                     "    let mut total = 0.0\n"
                                     "    for a in 0 ..< id.y:\n"
                                     "        @unroll(false)\n"
                                     "        for b in 0 ..< id.z:\n"
                                     "            if io.source[b] < 0.0 => continue\n"
                                     "            if io.source[b] > 9.0 => break\n"
                                     "            total += io.source[a + b]\n"
                                     "    io.target[id.x] = total\n"
                                     "\n"
                                     "@compute(64) fun cased(@thread_id id: int3){io}:\n"
                                     "    let mut total = 0.0\n"
                                     "    @unroll(false)\n"
                                     "    for i in 0 ..< id.x:\n"
                                     "        case i & 3:\n"
                                     "            0 => continue\n"
                                     "            1 => break\n"
                                     "            _ => total += io.source[i]\n"
                                     "    io.target[id.x] = total\n"
                                     "\n"
                                     "@compute(64) fun unrolled(@thread_id id: int3){io}:\n"
                                     "    let mut total = 0.0\n"
                                     "    @unroll\n"
                                     "    for i in 0 ..< 4:\n"
                                     "        total += io.source[id.x + i]\n"
                                     "    io.target[id.x] = total\n";

/// Each entry point of `k_hinted`, and the loop control of each `OpLoopMerge` SGL's own SPIR-V writes for it, in order.
struct hinted_entry
{
    cc::string_view name;
    cc::span<u32 const> controls;
};
constexpr u32 k_none = 0;
constexpr u32 k_dont_unroll = 2;
constexpr u32 k_kept_controls[] = {k_dont_unroll, k_none};
constexpr u32 k_inclusive_controls[] = {k_dont_unroll};
constexpr u32 k_outer_controls[] = {k_dont_unroll, k_none};
constexpr u32 k_inner_controls[] = {k_none, k_dont_unroll};
constexpr u32 k_cased_controls[] = {k_dont_unroll};
constexpr hinted_entry k_hinted_entries[] = {
    {"kept", k_kept_controls},   {"inclusive", k_inclusive_controls}, {"outer", k_outer_controls},
    {"inner", k_inner_controls}, {"cased", k_cased_controls},         {"unrolled", {}},
};

[[nodiscard]] cc::result<sgl::emitted_source, cc::string> native_of(cc::string_view source,
                                                                    cc::string_view entry,
                                                                    sgl::emit::target t)
{
    return sgl::compile_to_text(
        {.source = source, .entry_point = entry, .target = t, .native = sgl::emit::native_route::require});
}

/// The loop control of every `OpLoopMerge` in `words`, in the order the module holds them.
[[nodiscard]] cc::vector<u32> loop_controls(cc::span<u32 const> words)
{
    auto controls = cc::vector<u32>();
    for (auto at = isize(5); at < words.size(); at += isize(words[at] >> 16))
        if ((words[at] & 0xffffu) == 246) // OpLoopMerge
            controls.push_back(words[at + 3]);
    return controls;
}

[[nodiscard]] bool has_spirv_val()
{
#if defined(CC_OS_EMSCRIPTEN) || defined(CC_OS_IOS) || defined(CC_OS_TVOS)
    return false;
#elif defined(CC_OS_WINDOWS)
    return std::system("spirv-val --version > NUL 2>&1") == 0;
#else
    return std::system("spirv-val --version > /dev/null 2>&1") == 0;
#endif
}

/// Whether spirv-val takes `words`, written to a temporary file of their own; only where `has_spirv_val`.
[[nodiscard]] bool spirv_val_takes(cc::span<u32 const> words, cc::string_view name)
{
#if defined(CC_OS_EMSCRIPTEN) || defined(CC_OS_IOS) || defined(CC_OS_TVOS)
    (void)words;
    (void)name;
    return true;
#else
    auto const path = cc::temp_file_path(cc::format("sgl-unroll-{}", name), ".spv");
    {
        auto adapter = cc::file_write_stream_adapter::create(path);
        REQUIRE(adapter.has_value());
        auto stream = adapter.value().stream();
        REQUIRE(stream.write(words.as_bytes()).has_value());
        REQUIRE(stream.flush().has_value());
    }
    auto command = cc::format("spirv-val --target-env vulkan1.3 --scalar-block-layout \"{}\"", path);
    auto const takes = std::system(command.c_str_materialize()) == 0;
    (void)cc::remove_file(path);
    return takes;
#endif
}
} // namespace

TEST("sgl emit - @unroll(false) is DontUnroll on SGL's own SPIR-V, on its loop alone, past every exit (EMIT-291)")
{
    auto const validates = has_spirv_val();
    for (auto const& entry : k_hinted_entries)
    {
        auto const e = native_of(k_hinted, entry.name, sgl::emit::target::hlsl_vulkan);
        REQUIRE(e.has_value()).dump("entry", entry.name).dump("error", e.has_error() ? e.error() : cc::string());
        auto const controls = loop_controls(e.value().spirv);
        REQUIRE(controls.size() == entry.controls.size()).dump("entry", entry.name);
        for (auto k = isize(0); k < controls.size(); ++k)
            CHECK(controls[k] == entry.controls[k]).dump("entry", entry.name).dump("loop", k);
        if (validates)
            CHECK(spirv_val_takes(e.value().spirv, entry.name)).dump("entry", entry.name);
    }
    if (!validates)
        SKIP("no spirv-val on the path");
}

TEST("sgl emit - @unroll(false) heads its loop through SGL's DXIL passes, which drop the loop's structure (EMIT-291)")
{
    // the program a reader of the native route sees is the one the writer wrote from, its headers' hints among it;
    // slib's tests read the `llvm.loop` metadata of the DXIL itself, through DXC
    for (auto const& entry : k_hinted_entries)
    {
        auto const e = native_of(k_hinted, entry.name, sgl::emit::target::hlsl_dx12);
        REQUIRE(e.has_value()).dump("entry", entry.name).dump("error", e.has_error() ? e.error() : cc::string());
        REQUIRE(!e.value().dxil.empty());
        auto rolled = isize(0);
        for (auto const c : entry.controls)
            rolled += c == k_dont_unroll ? 1 : 0;
        CHECK(occurrences(e.value().text, " rolled\n") == rolled).dump("entry", entry.name).dump("program", e.value().text);
    }
}

TEST("sgl emit - an unrolled for past 256 copies is a loop that asks nothing of the target's unrolling")
{
    // CHK-389 writes it as an ordinary loop, so no route spells a hint: HLSL no [unroll], SPIR-V `None`
    auto const source = row_source(257);
    auto const spirv = native_of(source, "row", sgl::emit::target::hlsl_vulkan);
    REQUIRE(spirv.has_value()).dump("error", spirv.has_error() ? spirv.error() : cc::string());
    auto const controls = loop_controls(spirv.value().spirv);
    REQUIRE(controls.size() == 1);
    CHECK(controls[0] == k_none);
    auto const dxil = native_of(source, "row", sgl::emit::target::hlsl_dx12);
    REQUIRE(dxil.has_value()).dump("error", dxil.has_error() ? dxil.error() : cc::string());
    CHECK(!dxil.value().text.contains(" rolled\n"));
}

namespace
{
/// More shapes a hinted loop may take: nested in the inclusive range's own loop, walked, bounded, and with a subgroup
/// operation, which keeps DXIL's passes structured.
constexpr cc::string_view k_shapes = "require subgroups\n"
                                     "\n"
                                     "binding io:\n"
                                     "    source: buffer[float]\n"
                                     "    target: mut buffer[float]\n"
                                     "    n: int\n"
                                     "    limit: float\n"
                                     "\n"
                                     "@compute(64) fun rolled_around_plain(@thread_id id: int3){io}:\n"
                                     "    let mut total = 0.0\n"
                                     "    @unroll(false)\n"
                                     "    for k in 0 ..= id.y:\n"
                                     "        for i in 0 ..= id.x:\n"
                                     "            total += io.source[i + k]\n"
                                     "    io.target[id.x] = total\n"
                                     "\n"
                                     "@compute(64) fun plain_around_rolled(@thread_id id: int3){io}:\n"
                                     "    let mut total = 0.0\n"
                                     "    for k in 0 ..= id.y:\n"
                                     "        @unroll(false)\n"
                                     "        for i in 0 ..= id.x:\n"
                                     "            total += io.source[i + k]\n"
                                     "    io.target[id.x] = total\n"
                                     "\n"
                                     "@compute(64) fun walked(@thread_id id: int3){io}:\n"
                                     "    let mut total = 0.0\n"
                                     "    @unroll(false)\n"
                                     "    for i in (0 ..< 64).by(3).reversed:\n"
                                     "        total += io.source[i + id.x]\n"
                                     "    io.target[id.x] = total\n"
                                     "\n"
                                     "@compute(64) fun bounded(@thread_id id: int3){io}:\n"
                                     "    let mut total = 0.0\n"
                                     "    @unroll(false)\n"
                                     "    @max_iterations(16)\n"
                                     "    for i in 0 ..< id.x:\n"
                                     "        total += io.source[i]\n"
                                     "    io.target[id.x] = total\n"
                                     "\n"
                                     "@compute(64) fun waved(@thread_id id: int3){io}:\n"
                                     "    let mut total = 0.0\n"
                                     "    for k in 0 ..< io.n:\n"
                                     "        @unroll(false)\n"
                                     "        for i in 0 ..< io.n:\n"
                                     "            total += subgroup_add(io.source[i + k])\n"
                                     "            if total > io.limit => break\n"
                                     "            if io.source[i] < 0.0 => continue\n"
                                     "            total += 1.0\n"
                                     "    io.target[id.x] = total\n";

constexpr u32 k_rolled_around_plain_controls[] = {k_dont_unroll, k_none};
constexpr u32 k_plain_around_rolled_controls[] = {k_none, k_dont_unroll};
constexpr u32 k_walked_controls[] = {k_dont_unroll};
constexpr u32 k_bounded_controls[] = {k_dont_unroll};
constexpr u32 k_waved_controls[] = {k_none, k_dont_unroll};
constexpr hinted_entry k_shape_entries[] = {
    {"rolled_around_plain", k_rolled_around_plain_controls},
    {"plain_around_rolled", k_plain_around_rolled_controls},
    {"walked", k_walked_controls},
    {"bounded", k_bounded_controls},
    {"waved", k_waved_controls},
};
} // namespace

TEST("sgl emit - @unroll(false) on an inclusive range's loop, a walk, a bounded loop and a subgroup's loop is "
     "DontUnroll "
     "on its loop alone (EMIT-291)")
{
    auto const validates = has_spirv_val();
    for (auto const& entry : k_shape_entries)
    {
        auto const e = native_of(k_shapes, entry.name, sgl::emit::target::hlsl_vulkan);
        REQUIRE(e.has_value()).dump("entry", entry.name).dump("error", e.has_error() ? e.error() : cc::string());
        auto const controls = loop_controls(e.value().spirv);
        REQUIRE(controls.size() == entry.controls.size()).dump("entry", entry.name);
        for (auto k = isize(0); k < controls.size(); ++k)
            CHECK(controls[k] == entry.controls[k]).dump("entry", entry.name).dump("loop", k);
        if (validates)
            CHECK(spirv_val_takes(e.value().spirv, entry.name)).dump("entry", entry.name);

        // DXIL's passes keep the hint on the header of the loop it was written on alone
        auto const d = native_of(k_shapes, entry.name, sgl::emit::target::hlsl_dx12);
        REQUIRE(d.has_value()).dump("entry", entry.name).dump("error", d.has_error() ? d.error() : cc::string());
        auto rolled = isize(0);
        for (auto const c : entry.controls)
            rolled += c == k_dont_unroll ? 1 : 0;
        CHECK(occurrences(d.value().text, " rolled\n") == rolled).dump("entry", entry.name).dump("program", d.value().text);
    }
    if (!validates)
        SKIP("no spirv-val on the path");
}

namespace
{
/// The dilate pass of a depth of field: a bound read at run time, unrolled by 4 (CHK-578).
constexpr cc::string_view k_partial = "binding io:\n"
                                      "    source: buffer[float]\n"
                                      "    size: buffer[int]\n"
                                      "    target: mut buffer[float]\n"
                                      "\n"
                                      "@compute(64) fun dilate(@thread_id id: int3){io}:\n"
                                      "    let reach = io.size[0]\n"
                                      "    let mut widest = 0.0\n"
                                      "    @unroll(4)\n"
                                      "    for y in -reach ..= reach:\n"
                                      "        widest = max(widest, io.source[id.x + y])\n"
                                      "    io.target[id.x] = widest\n";

/// A compute stage summing the values `range` names, its loop unrolled by `n`.
cc::string partial_source(cc::string_view range, int n)
{
    return cc::format("binding io:\n"
                      "    source: buffer[float]\n"
                      "    size: buffer[int]\n"
                      "    target: mut buffer[float]\n"
                      "\n"
                      "@compute(64) fun row(@thread_id id: int3){{io}}:\n"
                      "    let a = io.size[0]\n"
                      "    let b = io.size[1]\n"
                      "    let mut total = 0.0\n"
                      "    @unroll({})\n"
                      "    for i in {}:\n"
                      "        total += io.source[i]\n"
                      "    io.target[id.x] = total\n",
                      n, range);
}
} // namespace

TEST("sgl emit - @unroll(n) is a loop of n copies per trip, then a loop of one per value left, with no hint (CHK-578)")
{
    auto const hlsl = text_of(k_partial, target::hlsl_dx12);
    // both bounds once, and no test of the range: a `..=` range holds a value (EVAL-101, CHK-579)
    CHECK(hlsl.contains("    const int first = -reach;\n"
                        "    const int last = reach;\n"
                        "    const uint span = uint(last) - uint(first);\n"))
        .dump("text", hlsl);
    CHECK(!hlsl.contains("if (")).dump("text", hlsl);
    // the trips and the values left, from the difference in uint, never forming its successor nor subtracting two ints
    CHECK(hlsl.contains("    const uint span = uint(last) - uint(first);\n"
                        "    const uint tail = span % 4u + 1u;\n"
                        "    const uint main = span / 4u + tail / 4u;\n"
                        "    const uint rest = tail % 4u;\n"))
        .dump("text", hlsl);
    // four copies per trip, each binding the variable, then one per value left; `at` is a uint, which the last trip
    // steps past the last value with no int overflowing, where the range ends at the largest int
    CHECK(hlsl.contains("    uint at = uint(first);\n"
                        "    uint trip = 0u;\n"
                        "    while (trip < main)\n"
                        "    {\n"
                        "        const int y = int(at);\n"
                        "        widest = max(widest, io_source[id.x + y]);\n"
                        "        const int y_1 = int(at + 1u);\n"))
        .dump("text", hlsl);
    CHECK(hlsl.contains("        const int y_3 = int(at + 3u);\n"));
    CHECK(hlsl.contains("        at = at + 4u;\n"
                        "        trip = trip + 1u;\n"));
    CHECK(hlsl.contains("    while (left < rest)\n"
                        "    {\n"
                        "        const int y_4 = int(at);\n"));
    CHECK(occurrences(hlsl, "widest = max(") == 5);

    for (auto const t : sgl::emit::all_targets())
    {
        auto const text = text_of(k_partial, t);
        CHECK(!text.contains("[unroll"));
        CHECK(!text.contains("[loop]"));
        CHECK(!text.contains("#pragma unroll"));
        CHECK(occurrences(text, "widest = max(") == 5).dump("text", text);
    }

    // SGL's own SPIR-V asks nothing of either loop, and its DXIL heads neither with a hint
    auto const spirv = native_of(k_partial, "dilate", target::hlsl_vulkan);
    REQUIRE(spirv.has_value()).dump("error", spirv.has_error() ? spirv.error() : cc::string());
    auto const controls = loop_controls(spirv.value().spirv);
    REQUIRE(controls.size() == 2);
    CHECK(controls[0] == k_none);
    CHECK(controls[1] == k_none);
    if (has_spirv_val())
        CHECK(spirv_val_takes(spirv.value().spirv, "dilate"));
    auto const dxil = native_of(k_partial, "dilate", target::hlsl_dx12);
    REQUIRE(dxil.has_value()).dump("error", dxil.has_error() ? dxil.error() : cc::string());
    REQUIRE(!dxil.value().dxil.empty());
    CHECK(!dxil.value().text.contains(" rolled\n"));
}

TEST("sgl emit - @unroll(n) counts the whole int range's 2^32 values exactly, by any n")
{
    // a `..=` holds `span + 1` values, 2^32 for the whole range, which no uint holds: `tail` is the last trip's share,
    // from 1 to n, and a share of n is one more trip
    auto const hlsl = text_of(partial_source("a ..= b", 2), target::hlsl_dx12);
    CHECK(hlsl.contains("const uint tail = span % 2u + 1u;\n")).dump("text", hlsl);
    CHECK(hlsl.contains("const uint main = span / 2u + tail / 2u;\n"));
    CHECK(hlsl.contains("const uint rest = tail % 2u;\n"));
    // the same arithmetic in 32 bits, against the count in 64, over the whole range and its neighbours
    for (u64 const values : {u64(1) << 32, (u64(1) << 32) - 1, (u64(1) << 31) + 1, u64(1), u64(7)})
        for (auto n = u32(2); n <= 256; ++n)
        {
            auto const span = u32(values - 1);
            auto const tail = span % n + 1u;
            auto const main = span / n + tail / n;
            auto const rest = tail % n;
            CHECK(u64(main) * n + rest == values).dump("n", n).dump("values", values);
            CHECK(rest < n);
        }

    // a `..<` runs `span` values, which a uint holds
    auto const below = text_of(partial_source("a ..< b", 3), target::hlsl_dx12);
    CHECK(below.contains("    if (a < b)\n")).dump("text", below);
    CHECK(below.contains("const uint span = uint(b) - uint(a);\n"));
    CHECK(below.contains("const uint main = span / 3u;\n"));
    CHECK(below.contains("const uint rest = span % 3u;\n"));
}

namespace
{
/// A compute stage summing the values `range` names, its loop unrolled by `n` and bounded to `m` iterations.
cc::string bounded_source(cc::string_view range, int n, int m)
{
    return cc::format("binding io:\n"
                      "    source: buffer[int]\n"
                      "    size: buffer[int]\n"
                      "    target: mut buffer[int]\n"
                      "\n"
                      "@compute(64) fun row(@thread_id id: int3){{io}}:\n"
                      "    let a = io.size[0]\n"
                      "    let b = io.size[1]\n"
                      "    let mut total = 0\n"
                      "    @unroll({})\n"
                      "    @max_iterations({})\n"
                      "    for i in {}:\n"
                      "        total += i\n"
                      "    io.target[id.x] = total\n",
                      n, m, range);
}
} // namespace

TEST("sgl emit - @unroll(n) with @max_iterations(m) is two loops of constant bounds that leave once their trips are "
     "run "
     "(CHK-578)")
{
    // 8 by 2: at most 4 trips of 2, and 1 value left, each loop leaving once its count of the run's min(count, 8) is run
    auto const hlsl = text_of(bounded_source("a ..< b", 2, 8), target::hlsl_dx12);
    CHECK(hlsl.contains("        const uint span = uint(b) - uint(a);\n"
                        "        const uint count = min(span, 8u);\n"
                        "        const int main = int(count / 2u);\n"
                        "        const int rest = int(count % 2u);\n"
                        "        for (int k = 0; k < 4; ++k)\n"
                        "        {\n"
                        "            if (k >= main)\n"
                        "            {\n"
                        "                break;\n"
                        "            }\n"
                        "            const int i = a + k * 2;\n"))
        .dump("text", hlsl);
    CHECK(hlsl.contains("            const int i_1 = a + k * 2 + 1;\n"));
    CHECK(hlsl.contains("        const int done = main * 2;\n"
                        "        for (int k_1 = 0; k_1 < 1; ++k_1)\n"
                        "        {\n"
                        "            if (k_1 >= rest)\n"
                        "            {\n"
                        "                break;\n"
                        "            }\n"
                        "            const int i_2 = a + done;\n"))
        .dump("text", hlsl);
    CHECK(!hlsl.contains("while ("));

    // the values left are n - 1 at most, and no more than m: 7 by 3 is 2 trips and 2 left, 3 by 4 none and 3 left
    auto const sevens = text_of(bounded_source("a ..= b", 3, 7), target::hlsl_dx12);
    CHECK(sevens.contains("const uint count = min(span, 6u) + 1u;\n")).dump("text", sevens);
    CHECK(sevens.contains("for (int k = 0; k < 2; ++k)\n"));
    CHECK(sevens.contains("for (int k_1 = 0; k_1 < 2; ++k_1)\n"));
    // EMIT-302 bounds each copy's sum with `min` on dx12
    CHECK(occurrences(sevens, "total = min(total + i") == 4);
    auto const short_bound = text_of(bounded_source("a ..< b", 4, 3), target::hlsl_dx12);
    CHECK(occurrences(short_bound, "for (") == 1).dump("text", short_bound);
    CHECK(short_bound.contains("for (int k = 0; k < 3; ++k)\n"));
    CHECK(occurrences(short_bound, "total = min(total + i") == 1);

    // a step whose values pass an int from the first is summed in uint and converted, so no product overflows
    auto const wide = text_of(bounded_source("(a ..< b).by(1000000000)", 2, 7), target::hlsl_dx12);
    CHECK(wide.contains("const int i = int(uint(first) + uint(k) * 2000000000u);\n")).dump("text", wide);
    CHECK(wide.contains("const int i_1 = int(uint(first) + uint(k) * 2000000000u + 1000000000u);\n"));
    CHECK(wide.contains("const int i_2 = int(uint(first) + uint(done) * 1000000000u);\n"));

    for (auto const t : sgl::emit::all_targets())
        for (auto const& source : {bounded_source("a ..< b", 2, 8), bounded_source("(a ..< b).by(1000000000)", 2, 7)})
        {
            auto const text = text_of(source, t);
            CHECK(!text.contains("[unroll")).dump("text", text);
            auto const sum = t == target::hlsl_dx12 ? "total = min(total + i" : "total = total + i";
            CHECK(occurrences(text, sum) == 3).dump("text", text);
        }
}

TEST("sgl emit - @unroll(n) takes an option as its count, at the value each compile gives it (CHK-578)")
{
    constexpr cc::string_view source = "@option const by = 3\n"
                                       "\n"
                                       "binding io:\n"
                                       "    source: buffer[float]\n"
                                       "    size: buffer[int]\n"
                                       "    target: mut buffer[float]\n"
                                       "\n"
                                       "fun summed(a: int, b: int){io} -> float:\n"
                                       "    let mut total = 0.0\n"
                                       "    @unroll(by)\n"
                                       "    for i in a ..< b:\n"
                                       "        total += io.source[i]\n"
                                       "    return total\n"
                                       "\n"
                                       "@compute(64) fun row(@thread_id id: int3){io}:\n"
                                       "    io.target[id.x] = summed(io.size[0], io.size[1])\n";
    for (auto const [value, n] : {cc::pair<cc::string_view, int>{"2", 2}, {"5", 5}, {"", 3}})
    {
        auto given = cc::vector<sgl::check::option_value>();
        if (!value.empty())
            given.push_back({.name = "by", .value = cc::string(value)});
        auto const r = sgl::compile_to_text(
            {.source = source, .entry_point = "row", .target = target::hlsl_dx12, .options = given});
        REQUIRE(r.has_value()).dump("error", r.has_error() ? r.error() : cc::string());
        auto const& text = r.value().text;
        // the body n + 1 times, and the trips counted by n
        CHECK(occurrences(text, "total = total + io_source[") == n + 1).dump("n", n).dump("text", text);
        CHECK(text.contains(cc::format("const uint main = span / {}u;\n", n))).dump("n", n).dump("text", text);
    }
}

TEST("sgl emit - @unroll(n) over constants whose trips pass an int forms each value in uint, so no product overflows")
{
    // the whole range but its last value by 2: 2^31 - 1 trips, whose `k * 2` would pass the largest int
    auto const whole = text_of(partial_source("-2147483647 - 1 ..< 2147483647", 2), target::hlsl_dx12);
    CHECK(whole.contains("int(uint(k) * 2u + 2147483648u)")).dump("text", whole);
    CHECK(whole.contains("int(uint(k) * 2u + 2147483649u)")).dump("text", whole);
    // a range whose trips stay small keeps int arithmetic
    auto const small = text_of(partial_source("0 ..< 10", 4), target::hlsl_dx12);
    CHECK(small.contains("k * 4 + 1")).dump("text", small);
}

TEST("sgl emit - @unroll(n) over constants is a for of whole trips and a for of the values left")
{
    // 10 values by 4: 2 trips of 4 copies, and 2 values left
    auto const hlsl = text_of(partial_source("0 ..< 10", 4), target::hlsl_dx12);
    CHECK(occurrences(hlsl, "for (") == 2).dump("text", hlsl);
    CHECK(occurrences(hlsl, "total = total + io_source[") == 5).dump("text", hlsl);
    CHECK(!hlsl.contains("while ("));
    // a count of whole trips leaves no loop of values left
    auto const whole = text_of(partial_source("0 ..< 12", 4), target::hlsl_dx12);
    CHECK(occurrences(whole, "for (") == 1).dump("text", whole);
    CHECK(occurrences(whole, "total = total + io_source[") == 4).dump("text", whole);
    // no more values than n are CHK-389's copies, of literal indices
    auto const copies = text_of(partial_source("0 ..< 3", 4), target::hlsl_dx12);
    CHECK(!copies.contains("for (")).dump("text", copies);
    CHECK(copies.contains("io_source[2]"));
}

TEST("sgl emit - @unroll(n) whose n + 1 copies pass the limit is an ordinary loop, which the warning says")
{
    for (auto const t : sgl::emit::all_targets())
    {
        auto const row = check_sources(read_prelude(), partial_source("a ..< b", 256));
        CHECK(reports_of(row)
              == "unroll-too-long user:[a ..< b] an unrolled for writes its body at most 256 times, and unrolling "
                 "by 256 writes it 257 times, so it is written as a loop\n");
        auto const looped = sgl::emit::emit(row.module, 0, t);
        CHECK(sgl::emit::dump_errors(looped) == "");
        CHECK(occurrences(looped.text, "total = total + io_source[") == 1).dump("text", looped.text);
        CHECK(!looped.text.contains("while ("));

        // by 255 is 256 copies, every one the limit allows
        CHECK(occurrences(text_of(partial_source("a ..< b", 255), t), "total = total + io_source[") == 256);
    }

    // inside 65 unrolled values, by 3 would write 260
    constexpr cc::string_view nested = "binding io:\n"
                                       "    source: buffer[float]\n"
                                       "    size: buffer[int]\n"
                                       "    target: mut buffer[float]\n"
                                       "\n"
                                       "@compute(64) fun grid(@thread_id id: int3){io}:\n"
                                       "    let b = io.size[0]\n"
                                       "    let mut total = 0.0\n"
                                       "    @unroll\n"
                                       "    for row in 0 ..< 65:\n"
                                       "        @unroll(3)\n"
                                       "        for column in 0 ..< b:\n"
                                       "            total += io.source[row * 64 + column]\n"
                                       "    io.target[id.x] = total\n";
    auto const grid = check_sources(read_prelude(), nested);
    CHECK(reports_of(grid)
          == "unroll-too-long user:[0 ..< b] an unrolled for writes its body at most 256 times, counted once per copy "
             "of the unrolled loops around it, and unrolling by 3 inside 65 copies would write 260, so it is written "
             "as a loop\n");
}

namespace
{
/// The shapes `@unroll(n)` takes beside the dilate pass's: bounds no constant, constants holding more values than n, walks
/// and a bounded loop, each in an entry point of its own.
constexpr cc::string_view k_partial_shapes = "binding io:\n"
                                             "    source: buffer[float]\n"
                                             "    size: buffer[int]\n"
                                             "    target: mut buffer[float]\n"
                                             "\n"
                                             "@compute(64) fun below(@thread_id id: int3){io}:\n"
                                             "    let mut total = 0.0\n"
                                             "    @unroll(3)\n"
                                             "    for i in io.size[0] ..< io.size[1]:\n"
                                             "        if io.source[i] < 0.0 => continue\n"
                                             "        total += io.source[i]\n"
                                             "        if total > 9.0 => break\n"
                                             "    io.target[id.x] = total\n"
                                             "\n"
                                             "@compute(64) fun constants(@thread_id id: int3){io}:\n"
                                             "    let mut total = 0.0\n"
                                             "    @unroll(4)\n"
                                             "    for i in 0 ..= 9:\n"
                                             "        total += io.source[id.x + i]\n"
                                             "    io.target[id.x] = total\n"
                                             "\n"
                                             "@compute(64) fun walked(@thread_id id: int3){io}:\n"
                                             "    let mut total = 0.0\n"
                                             "    @unroll(2)\n"
                                             "    for i in (0 ..< io.size[0]).by(3).reversed:\n"
                                             "        total += io.source[i]\n"
                                             "    io.target[id.x] = total\n"
                                             "\n"
                                             "@compute(64) fun bounded(@thread_id id: int3){io}:\n"
                                             "    let mut total = 0.0\n"
                                             "    @unroll(5)\n"
                                             "    @max_iterations(12)\n"
                                             "    for i in io.size[0] ..= io.size[1]:\n"
                                             "        total += io.source[i]\n"
                                             "    io.target[id.x] = total\n"
                                             "\n"
                                             "@compute(64) fun nested(@thread_id id: int3){io}:\n"
                                             "    let mut total = 0.0\n"
                                             "    @unroll(3)\n"
                                             "    for a in 0 ..< io.size[0]:\n"
                                             "        @unroll(2)\n"
                                             "        for b in 0 ..< io.size[1]:\n"
                                             "            total += io.source[a * 8 + b]\n"
                                             "    io.target[id.x] = total\n";

constexpr cc::string_view k_partial_shape_names[] = {"below", "constants", "walked", "bounded", "nested"};
} // namespace

TEST("sgl emit - @unroll(n) writes its body n + 1 times for any n, on every target, with no hint (CHK-578)")
{
    for (auto const n : {2, 3, 5, 7, 16})
        for (cc::string_view const range : {"a ..= b", "a ..< b"})
            for (auto const t : sgl::emit::all_targets())
            {
                auto const text = text_of(partial_source(range, n), t);
                CHECK(occurrences(text, "total = total + io_source[") == n + 1)
                    .dump("n", n)
                    .dump("range", range)
                    .dump("text", text);
                CHECK(!text.contains("[unroll")).dump("n", n);
                CHECK(!text.contains("[loop]")).dump("n", n);
                CHECK(!text.contains("#pragma unroll")).dump("n", n);
            }
}

TEST("sgl emit - every shape of @unroll(n) asks nothing of a target's unrolling, on SGL's SPIR-V and DXIL and in HLSL "
     "(CHK-578)")
{
    auto const validates = has_spirv_val();
    for (auto index = isize(0); index < isize(CC_ARRAY_COUNT_OF(k_partial_shape_names)); ++index)
    {
        auto const name = k_partial_shape_names[index];
        for (auto const t : sgl::emit::all_targets())
        {
            auto const e = emit_source(k_partial_shapes, index, t);
            CHECK(sgl::emit::dump_errors(e) == "").dump("target", int(t));
            CHECK(!e.text.contains("[unroll")).dump("entry", name).dump("text", e.text);
            CHECK(!e.text.contains("[loop]")).dump("entry", name).dump("text", e.text);
        }

        // every loop's control is None: a main loop and a loop of the values left, or the two of each loop in a nest
        auto const spirv = native_of(k_partial_shapes, name, target::hlsl_vulkan);
        REQUIRE(spirv.has_value()).dump("entry", name).dump("error", spirv.has_error() ? spirv.error() : cc::string());
        auto const controls = loop_controls(spirv.value().spirv);
        CHECK(controls.size() >= 2).dump("entry", name);
        for (auto k = isize(0); k < controls.size(); ++k)
            CHECK(controls[k] == k_none).dump("entry", name).dump("loop", k);
        if (validates)
            CHECK(spirv_val_takes(spirv.value().spirv, name)).dump("entry", name);

        auto const dxil = native_of(k_partial_shapes, name, target::hlsl_dx12);
        REQUIRE(dxil.has_value()).dump("entry", name).dump("error", dxil.has_error() ? dxil.error() : cc::string());
        REQUIRE(!dxil.value().dxil.empty());
        CHECK(occurrences(dxil.value().text, " rolled\n") == 0).dump("entry", name).dump("program", dxil.value().text);
    }
    if (!validates)
        SKIP("no spirv-val on the path");
}
