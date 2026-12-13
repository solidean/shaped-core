#include "../check/check-test-support.hh"
#include "emit-test-support.hh"

#include <shaped-graphics-language/driver/compile_to_text.hh>

using namespace sgl_test;
using sgl::emit::native_route;
using sgl::emit::target;

// `@invariant` on a position (CHK-581, EMIT-310): where it stands, and what each target writes of it.

namespace
{
constexpr auto k_head = cc::string_view("struct varyings:\n    @position");
constexpr auto k_tail = cc::string_view(R"( position: hpos4
    uv: float2

@vertex fun vs(@vertex_index i: int) -> varyings:
    let f = i as float
    return {position = hpos4(f * 0.5 + 0.25, f * f, 0.0, 1.0), uv = float2(f, 0.0)}

@pixel fun ps(p: varyings) -> float4 => float4(p.uv.x, p.uv.y, 0.0, 1.0)
)");

/// The program, its position invariant or not.
[[nodiscard]] cc::string program(bool invariant)
{
    auto text = cc::string(k_head);
    if (invariant)
        text += " @invariant";
    text += k_tail;
    return text;
}

[[nodiscard]] cc::result<sgl::emitted_source, cc::string> compiled(cc::string_view source,
                                                                   cc::string_view entry,
                                                                   target t,
                                                                   native_route native = native_route::text)
{
    return sgl::compile_to_text({.source = source, .entry_point = entry, .target = t, .native = native});
}

[[nodiscard]] cc::string report_of(cc::string_view source)
{
    auto const e = compiled(source, "vs", target::hlsl_dx12);
    return e.has_error() ? cc::string(e.error()) : cc::string();
}
} // namespace

TEST("sgl check - @invariant stands beside @position alone, and takes no argument")
{
    CHECK(report_of(program(true)) == "").dump("report", report_of(program(true)));

    auto const beside_link = report_of(R"(struct varyings:
    @position position: hpos4
    @invariant uv: float2

@vertex fun vs(@vertex_index i: int) -> varyings => {position = hpos4(0.0, 0.0, 0.0, 1.0), uv = float2(0.0, 0.0)}
)");
    CHECK(beside_link.contains("invalid-entry-point")).dump("report", beside_link);
    CHECK(beside_link.contains("@invariant stands beside @position alone, and 'uv' is no @position member"))
        .dump("report", beside_link);

    auto const argued = report_of(R"(struct varyings:
    @position @invariant(true) position: hpos4

@vertex fun vs(@vertex_index i: int) -> varyings => {position = hpos4(0.0, 0.0, 0.0, 1.0)}
)");
    CHECK(argued.contains("invalid-attribute-arguments")).dump("report", argued);
}

TEST("sgl emit - an invariant position is each target's own: precise in HLSL, @invariant in WGSL, [[invariant]] in MSL")
{
    for (auto const t : {target::hlsl_dx12, target::hlsl_vulkan})
    {
        auto const e = compiled(program(true), "vs", t);
        REQUIRE(e.has_value()).dump("error", e.has_error() ? e.error() : cc::string());
        CHECK(e.value().text.contains("    precise float4 position : SV_Position;\n")).dump("text", e.value().text);
    }
    auto const wgsl = compiled(program(true), "vs", target::wgsl);
    REQUIRE(wgsl.has_value()).dump("error", wgsl.has_error() ? wgsl.error() : cc::string());
    CHECK(wgsl.value().text.contains("@builtin(position) @invariant position: vec4f,")).dump("text", wgsl.value().text);
    auto const msl = compiled(program(true), "vs", target::msl);
    REQUIRE(msl.has_value()).dump("error", msl.has_error() ? msl.error() : cc::string());
    CHECK(msl.value().text.contains("float4 position [[position, invariant]];")).dump("text", msl.value().text);

    // a position without it stays as it was
    auto const plain = compiled(program(false), "vs", target::hlsl_dx12);
    REQUIRE(plain.has_value());
    CHECK(!plain.value().text.contains("precise")).dump("text", plain.value().text);
}

TEST("sgl emit - SGL's own SPIR-V decorates an invariant position Invariant, and nothing else")
{
    for (auto const invariant : {true, false})
    {
        auto const source = program(invariant);
        auto const e = compiled(source, "vs", target::hlsl_vulkan, native_route::require);
        REQUIRE(e.has_value()).dump("error", e.has_error() ? e.error() : cc::string());
        auto const& words = e.value().spirv;
        auto position = u32(0);
        auto decorated = cc::vector<u32>();
        for (auto at = isize(5); at < words.size(); at += isize(words[at] >> 16))
        {
            if ((words[at] & 0xffffu) != 71) // OpDecorate
                continue;
            if (words[at + 2] == 11 && words[at + 3] == 0) // BuiltIn Position
                position = words[at + 1];
            if (words[at + 2] == 18) // Invariant
                decorated.push_back(words[at + 1]);
        }
        REQUIRE(position != 0u);
        if (invariant)
        {
            CHECK(decorated.size() == 1);
            CHECK(decorated.contains(position));
        }
        else
            CHECK(decorated.empty());
    }
}
