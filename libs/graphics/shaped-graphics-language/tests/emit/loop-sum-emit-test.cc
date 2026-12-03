#include "emit-test-support.hh"

using namespace sgl_test;
using sgl::emit::target;

// EMIT-302, a workaround for a DXC bug (docs/bugs-external/dxc-loop-sum-closed-form-emits-i33): HLSL for dx12 bounds
// a loop's sum of a polynomial the loop changes with `min`, which changes nothing, so DXC keeps the loop rather than
// writing its closed form in an integer DXIL lacks; every other sum is written as it was.

namespace
{
constexpr cc::string_view k_sums
    = "require shader_int64\n"
      "\n"
      "binding io:\n"
      "    input: buffer[uint]\n"
      "    output: mut buffer[uint]\n"
      "\n"
      "@compute(64) fun sums(@thread_id id: int3){io}:\n"
      "    let i = id.x\n"
      "    let n = reinterpret_as_int(io.input[i] & 255u)\n"
      "    let mut a = 0\n"
      "    for k in 0 ..< n:\n"
      "        a += k\n"
      "    let mut b = 0u\n"
      "    let mut stride = 1u\n"
      "    while b < 1000u:\n"
      "        b = stride + b\n"
      "        stride += 1u\n"
      "    let mut c = 0\n"
      "    for k in 0 ..< n:\n"
      "        c -= k * 2\n"
      "    let mut pairs = 0\n"
      "    for x in 0 ..= n:\n"
      "        for y in 0 ..< n:\n"
      "            pairs += x\n"
      "    let mut wide = 0i64\n"
      "    for k in 0 ..< n:\n"
      "        wide += k as long\n"
      "    let mut constant = 0\n"
      "    for k in 0 ..< n:\n"
      "        constant += 5\n"
      "    let mut outside = a\n"
      "    outside += pairs\n"
      "    let mut product = 1\n"
      "    for k in 0 ..< n:\n"
      "        product = product * 3 + k\n"
      "    let mut loaded = 0u\n"
      "    for k in 0 ..< n:\n"
      "        loaded += io.input[k]\n"
      "    let mut masked = 0\n"
      "    for k in 0 ..< n:\n"
      "        masked += k & 3\n"
      "    let mut called = 0\n"
      "    for k in 0 ..< n:\n"
      "        called += abs(k - 4)\n"
      "    let mut lanes = int2(0)\n"
      "    for k in 0 ..< n:\n"
      "        lanes += int2(k)\n"
      "    io.output[4 * i] = (a + c + pairs + constant + outside + product + masked + called + lanes.x) as uint\n"
      "    io.output[4 * i + 1] = b + loaded\n"
      "    io.output[4 * i + 2] = (wide as ulong) as uint\n";

cc::string text_of(cc::string_view source, target t)
{
    auto const e = emit_source(source, 0, t);
    CHECK(sgl::emit::dump_errors(e) == "");
    return e.text;
}

[[nodiscard]] isize occurrences(cc::string_view text, cc::string_view part)
{
    auto count = isize(0);
    for (auto at = text.find(part); at >= 0; at = text.find(part, at + part.size()))
        ++count;
    return count;
}
} // namespace

TEST("sgl emit - HLSL for dx12 bounds a loop's sum of a polynomial the loop changes with min, and nothing else "
     "(EMIT-302)")
{
    auto const text = text_of(k_sums, target::hlsl_dx12);
    CHECK(text.contains("a = min(a + k, int(2147483647));")).dump("text", text);
    // the local on the right, in a `while`, unsigned
    CHECK(text.contains("b = min(stride + b, uint(4294967295u));")).dump("text", text);
    // the stride itself sums a constant
    CHECK(text.contains("stride = stride + 1u;")).dump("text", text);
    CHECK(text.contains("c = min(c - k_1 * 2, int(2147483647));")).dump("text", text);
    // what an outer loop changes counts in the inner one
    CHECK(text.contains("pairs = min(pairs + x, int(2147483647));")).dump("text", text);
    CHECK(text.contains("wide = min(wide + int64_t(k_2), int64_t(9223372036854775807LL));")).dump("text", text);
    // a constant step's closed form is linear, a sum outside a loop has none, and a product is no sum
    CHECK(text.contains("constant = constant + 5;")).dump("text", text);
    CHECK(text.contains("outside = outside + pairs;")).dump("text", text);
    CHECK(text.contains("product = product * 3 + k_4;")).dump("text", text);
    // a load, a bitwise operation and a builtin call are opaque to LLVM's loop analysis, so no closed form exists
    CHECK(text.contains("loaded = loaded + io_input[k_5];")).dump("text", text);
    CHECK(text.contains("masked = masked + (k_6 & 3);")).dump("text", text);
    CHECK(text.contains("called = called + abs(k_7 - 4);")).dump("text", text);
    // a vector is no scalar DXC's loop passes compute in closed form
    CHECK(text.contains("lanes = lanes + (int2)k_8;")).dump("text", text);
    CHECK(occurrences(text, "min(") == 5).dump("text", text);
}

TEST("sgl emit - only HLSL for dx12 bounds a loop's sum, since only DXIL meets DXC's closed form (EMIT-302)")
{
    // WGSL has no 64-bit integer to write the source in
    for (auto const t : {target::hlsl_vulkan, target::msl})
    {
        auto const text = text_of(k_sums, t);
        CHECK(!text.contains("min(")).dump("target", sgl::emit::to_string(t)).dump("text", text);
    }
}
