#include "emit-test-support.hh"

using namespace sgl_test;
using sgl::emit::target;

// EMIT-297: HLSL writes `and(a, b)` and `or(a, b)` where evaluating `b` regardless cannot be told from skipping it,
// and keeps the short circuit wherever it can.

namespace
{
/// The shape DXC 1.9 crashes on as `&&` (docs/bugs-external/dxc-short-circuit-over-cbuffer-struct-copy-crashes): a
/// struct copied whole out of a constant block between two short circuits, read in the second's right operand.
constexpr cc::string_view k_pure = "struct settings_t:\n"
                                   "    tint: float4\n"
                                   "    mode: int\n"
                                   "\n"
                                   "binding view:\n"
                                   "    settings: settings_t\n"
                                   "    limit: float\n"
                                   "\n"
                                   "struct pixel_input:\n"
                                   "    @position position: hpos4\n"
                                   "    @interpolate(.flat) kind: int\n"
                                   "    uv: float2\n"
                                   "\n"
                                   "@pixel struct target:\n"
                                   "    color: float4\n"
                                   "\n"
                                   "@pixel fun main_ps(p: pixel_input){view} -> target:\n"
                                   "    let kind = p.kind\n"
                                   "    let near = p.position.x > 0.5\n"
                                   "    let selected = kind == 3 or (kind == 8 and near)\n"
                                   "    let s = view.settings\n"
                                   "    let enabled = selected and s.mode > 0\n"
                                   "    let inside = any(p.uv > float2(0.25)) and all(p.uv < float2(view.limit))\n"
                                   "    let lit = not enabled or saturate(s.tint.x) * 2.0 > 1.0\n"
                                   "    let mut c = float3(0.0, 0.0, 0.0)\n"
                                   "    if enabled and inside and lit:\n"
                                   "        c = s.tint.xyz\n"
                                   "    return { color = float4(c.x, c.y, c.z, 1.0) }\n";

/// A right operand that may have no value, that reads what another invocation writes, or that takes a derivative.
constexpr cc::string_view k_impure
    = "binding data:\n"
      "    values: buffer[int]\n"
      "    out_values: mut buffer[int]\n"
      "    count: int\n"
      "    mode: int\n"
      "\n"
      "@workgroup binding shared:\n"
      "    total: int\n"
      "\n"
      "@compute(64) fun run(@thread_id id: int3){data, shared}:\n"
      "    let i = id.x\n"
      "    let d = data.count - i\n"
      "    let lanes = [1, 2, 3, 4]\n"
      "    let divides = d != 0 and 100 / d > 1\n"
      "    let in_range = i < data.count and data.values[i] > 0\n"
      "    let in_array = i < 4 and lanes[i] > 1\n"
      "    let together = i > 2 and shared.total > 0\n"
      "    let nested = i < data.count and (data.values[i] > 0 and data.mode > 0)\n"
      "    let either = data.mode == 0 or (i < data.count or data.values[0] > 0)\n"
      "    let flags = (if divides => 1 else 0) + (if in_range => 1 else 0) + (if in_array => 1 else 0)\n"
      "    let more = (if together => 1 else 0) + (if nested => 1 else 0) + (if either => 1 else 0)\n"
      "    data.out_values[i] = flags + more\n"
      "\n"
      "struct pixel_input:\n"
      "    @position position: hpos4\n"
      "    uv: float2\n"
      "\n"
      "@pixel struct target:\n"
      "    color: float4\n"
      "\n"
      "binding look:\n"
      "    on: int\n"
      "\n"
      "@pixel fun shade(p: pixel_input){look} -> target:\n"
      "    // a branch on a constant block's member is uniform, so the derivative may stand behind it\n"
      "    let sloped = look.on > 0 and ddx(p.uv.x) > 0.0\n"
      "    let flat = if sloped => 1.0 else 0.0\n"
      "    return { color = float4(flat, 0.0, 0.0, 1.0) }\n";

cc::string text_of(cc::string_view source, target t, isize entry = 0)
{
    auto const e = emit_source(source, entry, t);
    CHECK(sgl::emit::dump_errors(e) == "");
    return e.text;
}
} // namespace

TEST("sgl emit - HLSL writes and() and or() over a right operand that is pure, and the other targets && and ||")
{
    for (auto const t : {target::hlsl_dx12, target::hlsl_vulkan})
    {
        auto const text = text_of(k_pure, t);
        auto const name = sgl::emit::to_string(t);
        // nested: the inner `and` is pure, so the `or` over it is too
        CHECK(text.contains(" = or(kind == 3, and(kind == 8, near));\n")).dump("target", name).dump("text", text);
        // the repro's shape: a member of a struct copied from a constant block
        CHECK(text.contains(" = and(selected, s.mode > 0);\n")).dump("target", name).dump("text", text);
        // a vector's comparison reduced to a bool, and a constant block's own member
        CHECK(text.contains(" = and(any(p.uv > (float2)0.25), all(p.uv < (float2)view.limit));\n"))
            .dump("target", name)
            .dump("text", text);
        // a builtin with a value for every argument, and a `not` on the left
        CHECK(text.contains(" = or(!enabled, saturate(s.tint.x) * 2.0 > 1.0);\n")).dump("target", name).dump("text", text);
        CHECK(text.contains("if (and(and(enabled, inside), lit))\n")).dump("target", name).dump("text", text);
        CHECK(!text.contains("&&")).dump("target", name).dump("text", text);
        CHECK(!text.contains("||")).dump("target", name).dump("text", text);
    }
    for (auto const t : {target::wgsl, target::msl})
    {
        auto const text = text_of(k_pure, t);
        auto const name = sgl::emit::to_string(t);
        CHECK(text.contains("kind == 3 || (kind == 8 && near)")).dump("target", name).dump("text", text);
        CHECK(text.contains("selected && s.mode > 0")).dump("target", name).dump("text", text);
        for (auto const call : {" and(", "(and(", " or(", "(or("})
            CHECK(!text.contains(call)).dump("target", name).dump("call", call).dump("text", text);
    }
}

TEST("sgl emit - HLSL keeps && and || where the right operand may have no value, races or takes a derivative")
{
    for (auto const t : {target::hlsl_dx12, target::hlsl_vulkan})
    {
        auto const text = text_of(k_impure, t);
        auto const name = sgl::emit::to_string(t);
        // EVAL-84: an integer division by a divisor that may be zero
        CHECK(text.contains(" = d != 0 && 100 / d > 1;\n")).dump("target", name).dump("text", text);
        // EVAL-90: a buffer's element, and an array's, at an index the left operand bounds
        CHECK(text.contains(" = i < data.count && data_values[i] > 0;\n")).dump("target", name).dump("text", text);
        CHECK(text.contains(" = i < 4 && lanes[i] > 1;\n")).dump("target", name).dump("text", text);
        // workgroup memory, which another invocation writes
        CHECK(text.contains(" = i > 2 && shared_total > 0;\n")).dump("target", name).dump("text", text);
        // the outer right operand holds an element, the inner one is pure
        CHECK(text.contains(" = i < data.count && and(data_values[i] > 0, data.mode > 0);\n"))
            .dump("target", name)
            .dump("text", text);
        // an element at a literal index is still an element, and an `or` holding it is not pure
        CHECK(text.contains("data.mode == 0 || (i < data.count || data_values[0] > 0)"))
            .dump("target", name)
            .dump("text", text);

        auto const pixel = text_of(k_impure, t, 1);
        // a derivative depends on which invocations of the quad run it
        CHECK(pixel.contains("look.on > 0 && ddx_coarse(p.uv.x) > 0.0")).dump("target", name).dump("text", pixel);
        CHECK(!pixel.contains("and(")).dump("target", name).dump("text", pixel);
    }
}

namespace
{
/// A pure `and` guarding the body of a loop @unroll(n) copies (CHK-578), and of an inclusive range's do-while (EVAL-101).
constexpr cc::string_view k_in_loops = "binding io:\n"
                                       "    values: buffer[float]\n"
                                       "    out_values: mut buffer[float]\n"
                                       "    first: int\n"
                                       "    last: int\n"
                                       "    mode: int\n"
                                       "    cutoff: float\n"
                                       "\n"
                                       "@compute(64) fun unrolled(@thread_id id: int3){io}:\n"
                                       "    let mut total = 0.0\n"
                                       "    @unroll(2)\n"
                                       "    for i in io.first ..< io.last:\n"
                                       "        let v = io.values[i]\n"
                                       "        if v > io.cutoff and io.mode > 0:\n"
                                       "            total += v\n"
                                       "    io.out_values[id.x] = total\n"
                                       "\n"
                                       "@compute(64) fun inclusive(@thread_id id: int3){io}:\n"
                                       "    let mut total = 0.0\n"
                                       "    for i in io.first ..= io.last:\n"
                                       "        let v = io.values[i]\n"
                                       "        if v > io.cutoff and io.mode > 0:\n"
                                       "            total += v\n"
                                       "    io.out_values[id.x] = total\n";

/// How often `part` stands in `text`.
[[nodiscard]] isize occurrences(cc::string_view text, cc::string_view part)
{
    auto count = isize(0);
    for (auto at = text.find(part); at >= 0; at = text.find(part, at + part.size()))
        ++count;
    return count;
}
} // namespace

TEST("sgl emit - HLSL writes and() in each copy @unroll(n) makes, and beside an inclusive range's own && (EMIT-297)")
{
    for (auto const t : {target::hlsl_dx12, target::hlsl_vulkan})
    {
        auto const name = sgl::emit::to_string(t);
        // n + 1 copies of the body, each its own guard, and no short circuit of the program's left
        auto const unrolled = text_of(k_in_loops, t, 0);
        CHECK(occurrences(unrolled, "if (and(v") == 3).dump("target", name).dump("text", unrolled);
        CHECK(!unrolled.contains("&&")).dump("target", name).dump("text", unrolled);
        // the do-while's step is the writer's own `&&`, whose right operand has an effect, beside the program's `and`
        auto const inclusive = text_of(k_in_loops, t, 1);
        CHECK(occurrences(inclusive, "if (and(v") == 1).dump("target", name).dump("text", inclusive);
        CHECK(occurrences(inclusive, "&&") == 1).dump("target", name).dump("text", inclusive);
        CHECK(inclusive.contains(" && (++i, true));")).dump("target", name).dump("text", inclusive);
    }
}
