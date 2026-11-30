#include "native-debug-support.hh"

#include <nexus/test.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>

using namespace cc::primitive_defines;
using namespace sgl_test::native;

// EMIT-267: the variables a native route describes at `full`, where a pass leaves the source's local no let of its own.
// DXC's disassembly reads the DXIL half in slib's sgl-native-line-table-test.cc, which links DXC.

namespace
{
/// A struct parameter whose array an unrolled loop indexes: the caller's `b` is split into its fields, and the array's
/// piece is held in a variable that construct_ssa promotes once the indices are constants.
constexpr cc::string_view k_unrolled = "struct Boxes:\n"
                                       "    matrices: mat4[3]\n"
                                       "    active: float4\n"
                                       "\n"
                                       "binding work:\n"
                                       "    matrices: mat4[3]\n"
                                       "    active: float4\n"
                                       "    values: mut buffer[float]\n"
                                       "\n"
                                       "fun clipped(b: Boxes, p: float3) -> bool:\n"
                                       "    @unroll\n"
                                       "    for i in 0 ..< 3:\n"
                                       "        if b.active[i] != 0.0:\n"
                                       "            let q = b.matrices[i] * float4(p.x, p.y, p.z, 1.0)\n"
                                       "            if abs(q.x) < 0.5:\n"
                                       "                return true\n"
                                       "    return false\n"
                                       "\n"
                                       "@compute(64) fun cs(@thread_id id: int3){work}:\n"
                                       "    let boxes = Boxes(matrices = work.matrices, active = work.active)\n"
                                       "    let p = float3(id.x as float, 0.0, 0.0)\n"
                                       "    work.values[id.x] = if clipped(boxes, p) => 1.0 else 0.0\n";

/// Each way an inlined call binds a parameter with no let of its own: `x` an argument written at its one read
/// (EMIT-180), `s` an immutable local of the caller, `k` a literal.
constexpr cc::string_view k_parameters = "binding work:\n"
                                         "    values: mut buffer[float]\n"
                                         "    count: uint\n"
                                         "\n"
                                         "fun lifted(x: float) -> float:\n"
                                         "    let doubled = x * 2.0\n"
                                         "    return doubled + 1.0\n"
                                         "\n"
                                         "fun scaled(s: float, k: float) -> float:\n"
                                         "    let r = s * k\n"
                                         "    return r + s\n"
                                         "\n"
                                         "@compute(64) fun cs(@thread_id id: int3){work}:\n"
                                         "    let start = work.values[id.x]\n"
                                         "    let mut total = start\n"
                                         "    for step in 0 ..< (work.count as int):\n"
                                         "        total = total + lifted(step as float)\n"
                                         "    work.values[id.x] = total + scaled(start, 3.0)\n";

/// A split struct whose matrix field nothing reads: describing `f` makes `mat3` for the debugger before the program
/// needs it, after `uint2`.
constexpr cc::string_view k_type_order = "struct Frame:\n"
                                         "    turn: mat3\n"
                                         "    weight: float\n"
                                         "\n"
                                         "binding work:\n"
                                         "    values: mut buffer[float]\n"
                                         "    turn: mat3\n"
                                         "\n"
                                         "@compute(1) fun cs(@thread_id id: int3){work}:\n"
                                         "    let f = Frame(turn = work.turn, weight = work.values[0])\n"
                                         "    work.values[1] = f.weight * 2.0\n"
                                         "    let u = uint2(id.xy)\n"
                                         "    work.values[2] = (work.turn * float3(u.x as float, 1.0, 0.0)).x\n";

/// A vector parameter bound to an immutable local of the caller, which the body reads in its stead.
constexpr cc::string_view k_halved = "binding work:\n"
                                     "    values: mut buffer[float]\n"
                                     "\n"
                                     "fun halved(v: float3) -> float3:\n"
                                     "    let h = v * 0.5\n"
                                     "    return h + v\n"
                                     "\n"
                                     "@compute(1) fun cs(@thread_id id: int3){work}:\n"
                                     "    let a = float3(work.values[0], work.values[1], work.values[2])\n"
                                     "    let c = halved(a)\n"
                                     "    work.values[3] = c.x + c.y + c.z\n";

[[nodiscard]] cc::result<sgl::emitted_source, cc::string> compiled(cc::string_view source,
                                                                   sgl::emit::target target,
                                                                   sgl::emit::debug_info level)
{
    return sgl::compile_to_text({.source = source,
                                 .source_name = "variables.sgl",
                                 .entry_point = "cs",
                                 .target = target,
                                 .native = sgl::emit::native_route::require,
                                 .native_debug_info = level});
}

/// That describing the variables changes no instruction but the debug ones, against the lines alone and against none.
void check_unchanged(cc::string_view source)
{
    for (auto const target : {sgl::emit::target::hlsl_vulkan, sgl::emit::target::hlsl_dx12})
    {
        auto const none = compiled(source, target, sgl::emit::debug_info::none);
        auto const lines = compiled(source, target, sgl::emit::debug_info::lines);
        auto const full = compiled(source, target, sgl::emit::debug_info::full);
        REQUIRE(none.has_value()).dump("error", none.has_error() ? none.error() : cc::string());
        REQUIRE(lines.has_value()).dump("error", lines.has_error() ? lines.error() : cc::string());
        REQUIRE(full.has_value()).dump("error", full.has_error() ? full.error() : cc::string());
        if (target == sgl::emit::target::hlsl_vulkan)
        {
            CHECK(same<u32>(without_lines(full.value().spirv), without_lines(lines.value().spirv)));
            CHECK(same<u32>(without_lines(full.value().spirv), cc::span<u32 const>(none.value().spirv).subspan(5)));
            continue;
        }
        CHECK(same<byte>(part_of(full.value().dxil, "DXIL"), part_of(lines.value().dxil, "DXIL")));
        CHECK(same<byte>(part_of(full.value().dxil, "DXIL"), part_of(none.value().dxil, "DXIL")));
        CHECK(!part_of(full.value().dxil, "ILDB").empty());
    }
}
} // namespace

TEST("sgl native variables - an unrolled loop over a struct parameter's array compiles at full on both targets "
     "(EMIT-267)")
{
    for (auto const target : {sgl::emit::target::hlsl_vulkan, sgl::emit::target::hlsl_dx12})
    {
        auto const e = compiled(k_unrolled, target, sgl::emit::debug_info::full);
        REQUIRE(e.has_value()).dump("error", e.has_error() ? e.error() : cc::string());
        // the program the writer saw states `boxes` from each field's first leaf: the array's 0, the mask's 48
        CHECK(e.value().text.contains(":boxes %"));
        CHECK(e.value().text.contains(" 48\n"));
    }
    check_unchanged(k_unrolled);

    auto const e = compiled(k_unrolled, sgl::emit::target::hlsl_vulkan, sgl::emit::debug_info::full);
    REQUIRE(e.has_value());
    auto const described = debug_variables_of(e.value().spirv);
    // `boxes`, stated by its fields, each indexed down to its member
    CHECK(described.statements_of("boxes") >= 2);
    auto indexed = 0;
    for (auto const& s : described.statements)
        indexed += s.indexes > 0 ? 1 : 0;
    CHECK(indexed >= 2);
    // clipped's `b` reads `boxes`, and the unrolled counter `i` is each copy's literal: both are clipped's variables
    auto const clipped = described.function_named("clipped");
    REQUIRE(clipped != 0u);
    auto const* const b = described.named("b");
    REQUIRE(b != nullptr);
    CHECK(b->scope == clipped);
    CHECK(described.statements_of("b") >= 2);
    CHECK(described.statements_of("i") >= 1);
}

TEST("sgl native variables - a parameter whose argument is a parameter written at its one read is stated (EMIT-267)")
{
    // `p`'s argument is written where inner reads it, so `q`, bound to `p`, takes the value that read gives
    constexpr cc::string_view source = "binding work:\n"
                                       "    values: mut buffer[float]\n"
                                       "\n"
                                       "fun inner(q: float) -> float:\n"
                                       "    let t = q * 3.0\n"
                                       "    return t\n"
                                       "\n"
                                       "fun outer(p: float) -> float:\n"
                                       "    let u = inner(p)\n"
                                       "    return u\n"
                                       "\n"
                                       "@compute(1) fun cs(@thread_id id: int3){work}:\n"
                                       "    work.values[1] = outer(work.values[0] + 1.0)\n";
    check_unchanged(source);
    auto const e = compiled(source, sgl::emit::target::hlsl_vulkan, sgl::emit::debug_info::full);
    REQUIRE(e.has_value()).dump("error", e.has_error() ? e.error() : cc::string());
    auto const described = debug_variables_of(e.value().spirv);
    CHECK(described.statements_of("p") >= 1);
    CHECK(described.statements_of("q") >= 1);
    auto const* const q = described.named("q");
    REQUIRE(q != nullptr);
    CHECK(q->scope == described.function_named("inner"));
}

TEST("sgl native variables - a parameter bound to a let a pass merged into its temporary is stated (EMIT-267)")
{
    // `y`'s value is a block's result, whose temporary takes `y`'s place, so `v` reads that temporary
    constexpr cc::string_view source = "binding work:\n"
                                       "    values: mut buffer[float]\n"
                                       "\n"
                                       "fun lifted(a: float) -> float:\n"
                                       "    let s = a + 1.0\n"
                                       "    return s * a\n"
                                       "\n"
                                       "fun halved(v: float) -> float:\n"
                                       "    let h = v * 0.5\n"
                                       "    return h + v\n"
                                       "\n"
                                       "@compute(1) fun cs(@thread_id id: int3){work}:\n"
                                       "    let y = if work.values[0] > 0.0 => lifted(work.values[0]) else 2.0\n"
                                       "    work.values[1] = halved(y)\n";
    check_unchanged(source);
    auto const e = compiled(source, sgl::emit::target::hlsl_vulkan, sgl::emit::debug_info::full);
    REQUIRE(e.has_value()).dump("error", e.has_error() ? e.error() : cc::string());
    auto const described = debug_variables_of(e.value().spirv);
    auto const* const v = described.named("v");
    REQUIRE(v != nullptr);
    CHECK(v->scope == described.function_named("halved"));
    CHECK(described.statements_of("v") >= 1);
}

TEST("sgl native variables - a split struct's array held in memory is declared as its part of the struct (EMIT-267)")
{
    // without `@unroll`, `b.matrices[i]` indexes the array at run time, so `boxes`'s piece stays a variable in memory
    auto source = cc::string(k_unrolled);
    REQUIRE(source.replace_first("    @unroll\n", ""));
    check_unchanged(source);

    auto const e = compiled(source, sgl::emit::target::hlsl_vulkan, sgl::emit::debug_info::full);
    REQUIRE(e.has_value()).dump("error", e.has_error() ? e.error() : cc::string());
    auto const described = debug_variables_of(e.value().spirv);
    auto const* const b = described.named("boxes");
    REQUIRE(b != nullptr);
    auto declared = 0;
    for (auto const& s : described.statements)
        if (s.variable == b->id && s.is_declare)
        {
            ++declared;
            // `matrices`, the struct's member 0
            CHECK(s.indexes == 1u);
        }
    CHECK(declared >= 1);
}

TEST("sgl native variables - an inlined parameter is a variable of its callee, whatever its argument (EMIT-267)")
{
    check_unchanged(k_parameters);

    auto const e = compiled(k_parameters, sgl::emit::target::hlsl_vulkan, sgl::emit::debug_info::full);
    REQUIRE(e.has_value()).dump("error", e.has_error() ? e.error() : cc::string());
    auto const described = debug_variables_of(e.value().spirv);
    auto const lifted = described.function_named("lifted");
    auto const scaled = described.function_named("scaled");
    REQUIRE(lifted != 0u);
    REQUIRE(scaled != 0u);
    struct expected
    {
        cc::string_view name;
        u32 function;
    };
    for (auto const& [name, function] : {expected{"x", lifted}, expected{"s", scaled}, expected{"k", scaled}})
    {
        auto const* const v = described.named(name);
        REQUIRE(v != nullptr).context(name);
        CHECK(v->scope == function).context(name);
        CHECK(described.statements_of(name) >= 1).context(name);
    }
    // the caller's own keep theirs
    for (auto const name : {"id", "start", "total", "step", "doubled", "r"})
        CHECK(described.named(name) != nullptr).context(name);
}

TEST("sgl native variables - a vector parameter bound to its caller's local is stated with that local's value "
     "(EMIT-267)")
{
    auto const source = cc::string(k_halved);
    check_unchanged(source);
    auto const e = compiled(source, sgl::emit::target::hlsl_vulkan, sgl::emit::debug_info::full);
    REQUIRE(e.has_value()).dump("error", e.has_error() ? e.error() : cc::string());
    auto const described = debug_variables_of(e.value().spirv);
    auto const* const v = described.named("v");
    REQUIRE(v != nullptr);
    CHECK(v->scope == described.function_named("halved"));
    CHECK(described.statements_of("v") >= 1);
}

TEST("sgl native variables - a type made for a debug variable first keeps the program's types where they are "
     "(EMIT-267)")
{
    // the program declares `mat3` after `uint2`, as without the debug info, though `f`'s description made it first
    check_unchanged(k_type_order);
}
