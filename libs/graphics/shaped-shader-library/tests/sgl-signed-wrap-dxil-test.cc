#include <clean-core/string/format.hh>
#include <nexus/test.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>
#include <shaped-shader-compiler-dxc/compiler.hh>

using namespace cc::primitive_defines;

// EMIT-296: SGL's own DXIL marks a signed sum, difference, product, negation and left shift a program wrote `nsw`, as
// DXC marks HLSL's `+`, `-`, `*` and unary minus; an unsigned operation, an inclusive range's counter and an operation
// a pass runs ahead of its branch carry none.
// The validator takes it.

namespace
{
constexpr cc::string_view k_source = "require shader_int16\n"
                                     "require shader_int64\n"
                                     "\n"
                                     "binding io:\n"
                                     "    ints: mut buffer[int]\n"
                                     "    uints: mut buffer[uint]\n"
                                     "    shorts: mut buffer[short2]\n"
                                     "    longs: mut buffer[long]\n"
                                     "    floats: mut buffer[float]\n"
                                     "\n"
                                     "@compute(64) fun signed_ops(@thread_id id: int3){io}:\n"
                                     "    let a = io.ints[id.x]\n"
                                     "    let b = io.ints[id.y]\n"
                                     "    io.ints[0] = a + b\n"
                                     "    io.ints[1] = a - b\n"
                                     "    io.ints[2] = a * b\n"
                                     "    io.ints[3] = -a\n"
                                     "    io.ints[4] = a << b\n"
                                     "\n"
                                     "@compute(64) fun unsigned_ops(@thread_id id: int3){io}:\n"
                                     "    let a = io.uints[id.x]\n"
                                     "    let b = io.uints[id.y]\n"
                                     "    io.uints[0] = a + b\n"
                                     "    io.uints[1] = a - b\n"
                                     "    io.uints[2] = a * b\n"
                                     "    io.uints[3] = a << b\n"
                                     "\n"
                                     "@compute(64) fun narrow_and_wide(@thread_id id: int3){io}:\n"
                                     "    let s = io.shorts[id.x]\n"
                                     "    io.shorts[0] = short2(s.x + s.y, -s.x)\n"
                                     "    let l = io.longs[id.x]\n"
                                     "    io.longs[0] = l * l - (l << 3)\n"
                                     "\n"
                                     "@compute(64) fun inclusive_counter(@thread_id id: int3){io}:\n"
                                     "    let first = io.ints[0]\n"
                                     "    let last = io.ints[1]\n"
                                     "    let mut total = 0.0\n"
                                     "    for i in first ..= last:\n"
                                     "        total += io.floats[i]\n"
                                     "    io.floats[id.x] = total\n";

/// The 32-bit operations alone, which DXC compiles as SGL's text writes them with no 16-bit types to enable.
constexpr cc::string_view k_text_source = "binding io:\n"
                                          "    ints: mut buffer[int]\n"
                                          "\n"
                                          "@compute(64) fun signed_ops(@thread_id id: int3){io}:\n"
                                          "    let a = io.ints[id.x]\n"
                                          "    let b = io.ints[id.y]\n"
                                          "    io.ints[0] = a + b\n"
                                          "    io.ints[1] = a - b\n"
                                          "    io.ints[2] = a * b\n"
                                          "    io.ints[3] = -a\n"
                                          "    io.ints[4] = a << b\n";

/// How often `part` stands in `text`.
[[nodiscard]] isize occurrences(cc::string_view text, cc::string_view part)
{
    auto count = isize(0);
    for (auto at = text.find(part); at >= 0; at = text.find(part, at + part.size()))
        ++count;
    return count;
}

struct case_
{
    cc::string_view entry;
    /// What SGL's own DXIL holds, and how often.
    cc::span<cc::string_view const> parts;
    cc::span<isize const> counts;
};

constexpr cc::string_view k_signed_parts[]
    = {"= add nsw i32 ", "= sub nsw i32 %", "= mul nsw i32 ", "= sub nsw i32 0, ", "= shl nsw i32 "};
constexpr isize k_signed_counts[] = {1, 1, 1, 1, 1};
constexpr cc::string_view k_unsigned_parts[] = {" nsw ", "= add i32 ", "= sub i32 ", "= mul i32 ", "= shl i32 "};
constexpr isize k_unsigned_counts[] = {0, 1, 1, 1, 1};
constexpr cc::string_view k_width_parts[]
    = {"= add nsw i16 ", "= sub nsw i16 0, ", "= mul nsw i64 ", "= sub nsw i64 ", "= shl nsw i64 "};
constexpr isize k_width_counts[] = {1, 1, 1, 1, 1};
constexpr cc::string_view k_counter_parts[] = {" nsw ", "= add i32 "};
constexpr isize k_counter_counts[] = {0, 1};
constexpr case_ k_cases[] = {
    {"signed_ops", k_signed_parts, k_signed_counts},
    {"unsigned_ops", k_unsigned_parts, k_unsigned_counts},
    {"narrow_and_wide", k_width_parts, k_width_counts},
    {"inclusive_counter", k_counter_parts, k_counter_counts},
};
} // namespace

TEST("slib - SGL's DXIL marks a signed operation a program wrote nsw, and nothing else, and the validator takes it "
     "(EMIT-296)")
{
    auto compiler = ssc::dxc::compiler::create();
    if (compiler.has_error())
        SKIP("no DXC");
    for (auto const& c : k_cases)
    {
        auto const native = sgl::compile_to_text({.source = k_source,
                                                  .entry_point = c.entry,
                                                  .target = sgl::emit::target::hlsl_dx12,
                                                  .native = sgl::emit::native_route::require});
        REQUIRE(native.has_value()).dump("entry", c.entry).dump("error", native.has_error() ? native.error() : "");
        REQUIRE(!native.value().dxil.empty());
        auto const refused = compiler.value().validate(native.value().dxil);
        CHECK(!refused.has_value()).dump("entry", c.entry).dump("validator", refused.value_or(cc::string()));
        auto const ours = compiler.value().disassemble(native.value().dxil);
        REQUIRE(ours.has_value());
        for (auto k = isize(0); k < c.parts.size(); ++k)
            CHECK(occurrences(ours.value(), c.parts[k]) == c.counts[k])
                .dump("entry", c.entry)
                .dump("part", c.parts[k])
                .dump("ours", ours.value());
    }
}

#ifdef CC_OS_WINDOWS // DXC compiles DXIL only on Windows, where its reflection is
TEST("slib - DXC's compile of SGL's text marks the signed sum, difference, product and negation nsw too (EMIT-296)")
{
    // DXC marks no left shift, which SGL's DXIL does, since a signed shift's overflow has no value either (EVAL-86)
    auto compiler = ssc::dxc::compiler::create();
    if (compiler.has_error())
        SKIP("no DXC");
    auto const text = sgl::compile_to_text({.source = k_text_source,
                                            .entry_point = "signed_ops",
                                            .target = sgl::emit::target::hlsl_dx12,
                                            .native = sgl::emit::native_route::text});
    REQUIRE(text.has_value());
    auto const built = compiler.value().compile({.source = text.value().text,
                                                 .entry_point = text.value().entry_point,
                                                 .stage = sg::shader_stage::compute,
                                                 .model = ssc::dxc::shader_model::sm_6_6});
    REQUIRE(built.has_value()).dump("dxc", built.has_error() ? built.error().to_string() : cc::string());
    auto const theirs = compiler.value().disassemble(built.value().bytecode);
    REQUIRE(theirs.has_value());
    CHECK(occurrences(theirs.value(), "= add nsw i32 ") >= 1).dump("theirs", theirs.value());
    CHECK(occurrences(theirs.value(), "= sub nsw i32 ") >= 1).dump("theirs", theirs.value());
    CHECK(occurrences(theirs.value(), "= mul nsw i32 ") >= 1).dump("theirs", theirs.value());
}
#endif
