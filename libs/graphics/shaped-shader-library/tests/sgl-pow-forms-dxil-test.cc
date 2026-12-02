#include <clean-core/string/format.hh>
#include <nexus/test.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>
#include <shaped-shader-compiler-dxc/compiler.hh>

using namespace cc::primitive_defines;

// EMIT-300: `pow` of a constant `-n`, `n + 0.5` or `-(n + 0.5)` is EMIT-294's chain with a square root and a division.
// DXIL's validator takes SGL's own DXIL of each form at each level, and at `.ieee` the 0 added after the root stands
// in DXC's output of SGL's HLSL as in SGL's own, on dx12 and on vulkan, where DXC's optimizer and spirv-opt could drop
// it were the level's flags not stating that a zero's sign counts.

namespace
{
/// The exponents of EMIT-300's forms, and one that keeps its `pow`.
constexpr cc::string_view k_exponents[]
    = {"0.5", "1.5", "256.5", "-0.5", "-2.5", "-256.5", "-1.0", "-3.0", "-256.0", "0.25"};

constexpr sgl::check::float_level k_levels[] = {sgl::check::float_level::fast, sgl::check::float_level::specials,
                                                sgl::check::float_level::precise, sgl::check::float_level::ieee};

/// A float, a half and the two lanes of a float2 to the power `e`: four results, each written once.
[[nodiscard]] cc::string program_of(cc::string_view e)
{
    return cc::format("require shader_f16\n"
                      "\n"
                      "binding work:\n"
                      "    values: mut buffer[float4]\n"
                      "\n"
                      "@compute(64) fun cs(@thread_id id: int3){{work}}:\n"
                      "    let v = work.values[id.x]\n"
                      "    let pair = pow(float2(v.y, v.z), float2({0}))\n"
                      "    work.values[id.x] = float4(pow(v.x, {0}), float(pow(half(v.w), half({0}))), pair.x, "
                      "pair.y)\n",
                      e);
}

[[nodiscard]] cc::result<sgl::emitted_source, cc::string> compiled(cc::string_view e,
                                                                   sgl::emit::target t,
                                                                   sgl::check::float_level level,
                                                                   sgl::emit::native_route route)
{
    return sgl::compile_to_text({.source = program_of(e),
                                 .entry_point = "cs",
                                 .target = t,
                                 .float_floor = level,
                                 .device_features = sgl::check::feature_set(sgl::check::feature::shader_f16),
                                 .native = route});
}

/// DXC's arguments for SGL's HLSL at `level`, as slib hands them (EMIT-185), and its 16-bit types.
[[nodiscard]] ssc::dxc::compile_options options_of(sgl::emitted_source const& e, ssc::dxc::compile_target target)
{
    auto options = ssc::dxc::compile_options{.target = target, .warnings_as_errors = false};
    for (auto const& arg : e.dxc_args)
        options.extra_args.push_back(arg);
    options.extra_args.push_back(cc::string("-enable-16bit-types"));
    if (e.float_guarantee != sgl::check::float_level::fast)
        options.extra_args.push_back(cc::string("-Gis"));
    if (e.float_guarantee == sgl::check::float_level::ieee)
    {
        options.extra_args.push_back(cc::string("-denorm"));
        options.extra_args.push_back(cc::string("preserve"));
    }
    return options;
}

/// How many lines of a DXIL disassembly add a float's or a half's 0 to a value: a literal 0, or a value SGL's DXIL
/// converts from one, as it writes `half(0.0)`.
[[nodiscard]] isize zero_sums_of(cc::string_view disassembly)
{
    auto zeros = cc::vector<cc::string>();
    zeros.push_back(cc::string("0.000000e+00"));
    zeros.push_back(cc::string("0xH0000"));
    auto count = isize(0);
    auto start = isize(0);
    while (start < disassembly.size())
    {
        auto end = disassembly.find('\n', start);
        if (end < 0)
            end = disassembly.size();
        auto line = disassembly.subview(cc::offset_size{.offset = start, .size = end - start});
        while (line.starts_with(" "))
            line = line.subview(cc::offset_size{.offset = 1, .size = line.size() - 1});
        if (line.ends_with(" = fptrunc float 0.000000e+00 to half"))
            zeros.push_back(cc::string(line.subview(cc::offset_size{.offset = 0, .size = line.find(' ')})));
        if (line.contains(" = fadd "))
            for (auto const& zero : zeros)
                if (line.ends_with(cc::format(", {}", zero)))
                {
                    ++count;
                    break;
                }
        start = end + 1;
    }
    return count;
}

/// How many `OpFAdd` of a SPIR-V module add a constant 0, of a float, a half or a vector of either, to a value.
[[nodiscard]] isize zero_sums_of(cc::span<u32 const> module)
{
    constexpr u32 k_op_constant = 43, k_op_constant_composite = 44, k_op_constant_null = 46, k_op_fconvert = 115,
                  k_op_fadd = 129;
    REQUIRE(module.size() >= 5);
    auto is_zero = cc::vector<bool>::create_filled(isize(module[3]), false);
    auto const zero = [&](u32 id) { return id < u32(is_zero.size()) && is_zero[id]; };
    auto count = isize(0);
    for (auto at = isize(5); at < module.size();)
    {
        auto const words = isize(module[at] >> 16);
        auto const op = module[at] & 0xffffu;
        REQUIRE(words > 0);
        REQUIRE(at + words <= module.size());
        auto const word = [&](isize i) { return module[at + i]; };
        if (op == k_op_constant && words == 4 && word(3) == 0 && word(2) < u32(is_zero.size()))
            is_zero[word(2)] = true;
        if (op == k_op_constant_null && word(2) < u32(is_zero.size()))
            is_zero[word(2)] = true;
        // SGL's SPIR-V converts a float's 0 to a half's, as it writes `half(0.0)`
        if (op == k_op_fconvert && words == 4 && zero(word(3)) && word(2) < u32(is_zero.size()))
            is_zero[word(2)] = true;
        if (op == k_op_constant_composite && word(2) < u32(is_zero.size()))
        {
            auto all = words > 3;
            for (auto i = isize(3); i < words; ++i)
                all = all && zero(word(i));
            is_zero[word(2)] = all;
        }
        if (op == k_op_fadd && words == 5 && (zero(word(3)) || zero(word(4))))
            ++count;
        at += words;
    }
    return count;
}

[[nodiscard]] cc::vector<u32> words_of(sg::compiled_shader const& shader)
{
    auto words = cc::vector<u32>();
    auto const bytes = cc::span<byte const>(shader.bytecode.data(), shader.bytecode.size());
    for (auto i = isize(0); i + 3 < bytes.size(); i += 4)
        words.push_back(u32(bytes[i]) | u32(bytes[i + 1]) << 8 | u32(bytes[i + 2]) << 16 | u32(bytes[i + 3]) << 24);
    return words;
}
} // namespace

TEST("slib - DXIL's validator takes SGL's own DXIL of every form of EMIT-300 at every level (EMIT-300)")
{
    auto compiler = ssc::dxc::compiler::create();
    if (compiler.has_error())
        SKIP("no DXC");
    for (auto const e : k_exponents)
        for (auto const level : k_levels)
        {
            auto const native = compiled(e, sgl::emit::target::hlsl_dx12, level, sgl::emit::native_route::require);
            REQUIRE(native.has_value()).dump("exponent", e).dump("error", native.has_error() ? native.error() : "");
            REQUIRE(!native.value().dxil.empty());
            auto const refused = compiler.value().validate(native.value().dxil);
            CHECK(!refused.has_value())
                .dump("exponent", e)
                .dump("level", u8(level))
                .dump("validator", refused.value_or(cc::string()));
        }
}

TEST("slib - at .ieee the 0 added after pow(x, n + 0.5)'s root stands in SGL's DXIL and DXC's, and nowhere below "
     "(EMIT-300)")
{
    auto compiler = ssc::dxc::compiler::create();
    if (compiler.has_error())
        SKIP("no DXC");
#ifndef CC_OS_WINDOWS
    SKIP("DXC compiles DXIL only on Windows, where its reflection is");
#endif
    for (auto const e : {"0.5", "1.5", "256.5"})
        for (auto const level : {sgl::check::float_level::precise, sgl::check::float_level::ieee})
        {
            // the float, the half and the two lanes each add one 0 at .ieee
            auto const expected = level == sgl::check::float_level::ieee ? 4 : 0;
            auto const native = compiled(e, sgl::emit::target::hlsl_dx12, level, sgl::emit::native_route::require);
            REQUIRE(native.has_value());
            auto const ours = compiler.value().disassemble(native.value().dxil);
            REQUIRE(ours.has_value());
            CHECK(zero_sums_of(ours.value()) == expected).dump("exponent", e).dump("ours", ours.value());

            auto const text = compiled(e, sgl::emit::target::hlsl_dx12, level, sgl::emit::native_route::text);
            REQUIRE(text.has_value());
            auto const built = compiler.value().compile({.source = text.value().text,
                                                         .entry_point = text.value().entry_point,
                                                         .stage = sg::shader_stage::compute,
                                                         .model = ssc::dxc::shader_model::sm_6_6},
                                                        options_of(text.value(), ssc::dxc::compile_target::dxil));
            REQUIRE(built.has_value())
                .dump("exponent", e)
                .dump("dxc", built.has_error() ? built.error().to_string() : cc::string())
                .dump("text", text.value().text);
            auto const theirs = compiler.value().disassemble(built.value().bytecode);
            REQUIRE(theirs.has_value());
            CHECK(zero_sums_of(theirs.value()) == expected)
                .dump("exponent", e)
                .dump("level", u8(level))
                .dump("text", text.value().text)
                .dump("theirs", theirs.value());
        }
}

TEST("slib - at .ieee the 0 added after pow(x, n + 0.5)'s root stands in SGL's SPIR-V and in DXC's after spirv-opt "
     "(EMIT-300)")
{
    auto compiler = ssc::dxc::compiler::create();
    if (compiler.has_error())
        SKIP("no DXC");
    for (auto const e : {"0.5", "1.5", "256.5"})
        for (auto const level : {sgl::check::float_level::precise, sgl::check::float_level::ieee})
        {
            auto const is_ieee = level == sgl::check::float_level::ieee;
            auto const native = compiled(e, sgl::emit::target::hlsl_vulkan, level, sgl::emit::native_route::require);
            REQUIRE(native.has_value());
            // SGL's own SPIR-V adds the float2's 0 as one vector
            CHECK(zero_sums_of(native.value().spirv) == (is_ieee ? 3 : 0)).dump("exponent", e).dump("level", u8(level));

            auto const text = compiled(e, sgl::emit::target::hlsl_vulkan, level, sgl::emit::native_route::text);
            REQUIRE(text.has_value());
            auto const built = compiler.value().compile(
                {.source = text.value().text, .entry_point = text.value().entry_point, .stage = sg::shader_stage::compute},
                options_of(text.value(), ssc::dxc::compile_target::spirv));
            REQUIRE(built.has_value())
                .dump("exponent", e)
                .dump("dxc", built.has_error() ? built.error().to_string() : cc::string())
                .dump("text", text.value().text);
            // DXC may add the float2's 0 as one vector or lane by lane
            auto const sums = zero_sums_of(words_of(built.value()));
            if (is_ieee)
                CHECK((sums == 3 || sums == 4)).dump("exponent", e).dump("sums", sums).dump("text", text.value().text);
            else
                CHECK(sums == 0).dump("exponent", e).dump("text", text.value().text);
        }
}
