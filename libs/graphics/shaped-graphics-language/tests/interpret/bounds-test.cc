#include "driver-test-support.hh"

using namespace sgl_test;

// A bounding run: what a GPU may give for each float under the entry point's `@float` level (EVAL-6).

namespace
{
f32 const k_nan = cc::bit_cast<f32>(0x7fc0'0000u);

/// What one bounding run of a test stored into `io.output`, and the range of each element.
struct bounded
{
    cc::pinned_data<byte> output;
    cc::pinned_data<f32> bounds;

    [[nodiscard]] f32 value(isize i) const { return float_at(output, i); }
    [[nodiscard]] bool is_exact(isize i) const { return bounds[2 * i] != bounds[2 * i]; }
    [[nodiscard]] f32 least(isize i) const { return bounds[2 * i]; }
    [[nodiscard]] f32 most(isize i) const { return bounds[2 * i + 1]; }
    [[nodiscard]] bool holds(isize i, f32 v) const { return least(i) <= v && v <= most(i); }
};

/// `body` as a test over `io.input`, holding `input`, and `io.output`, of `outputs` floats, run bounding.
/// `prefix` stands before the binding: a `require` or a function the test calls.
bounded run_bounded(cc::string_view body,
                    cc::pinned_data<byte> const& input,
                    isize outputs,
                    sgl::check::float_level floor = sgl::check::float_level::fast,
                    cc::string_view prefix = "")
{
    auto result = bounded{.output = cc::pinned_data<byte>::create_filled(outputs * 4, byte(0)),
                          .bounds = cc::pinned_data<f32>::create_filled(outputs * 2, k_nan)};
    auto const bindings = sgl::check::driver_bindings{
        .groups = {{.name = "io",
                    .members = {{.name = "input", .bytes = input},
                                {.name = "output", .mutable_bytes = result.output, .bounds = result.bounds}}}}};
    auto source = cc::string("require shader_f16\n");
    source += prefix;
    source += "binding io:\n    input: buffer[float]\n    output: mut buffer[float]\n";
    source += "test {io}:\n";
    source += body;
    source += "    true // its stores are what it checks\n";
    CHECK(driven_failures_of(source, bindings, {.bounds_floats = true, .float_floor = floor}) == "");
    return result;
}

/// `a * b - a` of halves, whose product cancels against `a` where `b` is near 1.
constexpr cc::string_view k_cancelling = "    let a = io.input[0] as half\n"
                                         "    let b = io.input[1] as half\n"
                                         "    io.output[0] = (a * b - a) as float\n"
                                         "    io.output[1] = (a * b) as float\n";
} // namespace

TEST("sgl interpret bounds - a half operation may keep a float's precision where its level may contract")
{
    // half_arithmetic.sgl's element 115, which Intel's Arc computes at a float's precision
    for (auto const level : {sgl::check::float_level::fast, sgl::check::float_level::specials})
    {
        auto const r = run_bounded(k_cancelling, floats(30.984375f, 0.99560546875f), 2, level);
        CHECK(r.value(0) == -0.140625f);
        CHECK(r.holds(0, -0.140625f));
        // the product kept at a float's precision, then the subtraction too, and that rounded to a half at the end
        CHECK(r.holds(0, 30.984375f * 0.99560546875f - 30.984375f));
        CHECK(r.holds(0, -0.1361083984375f));
        CHECK(r.most(0) - r.least(0) < 0.01f);
        // a product of two halves is exact in a float, which its range reaches
        CHECK(r.holds(1, 30.984375f * 0.99560546875f));
    }
}

TEST("sgl interpret bounds - at precise and above a half operation rounds, so its range is its value")
{
    for (auto const level : {sgl::check::float_level::precise, sgl::check::float_level::ieee})
    {
        auto const r = run_bounded(k_cancelling, floats(30.984375f, 0.99560546875f), 2, level);
        CHECK(r.value(0) == -0.140625f);
        CHECK(r.is_exact(0));
        CHECK(r.is_exact(1));
    }
}

TEST("sgl interpret bounds - the level a test reaches is the one a bounding run takes")
{
    auto const prefix = "@float(.precise) fun cancelled(a: half, b: half) -> half:\n    return a * b - a\n";
    auto const r = run_bounded("    io.output[0] = cancelled(io.input[0] as half, io.input[1] as half) as float\n",
                               floats(30.984375f, 0.99560546875f), 1, sgl::check::float_level::fast, prefix);
    CHECK(r.is_exact(0));
}

TEST("sgl interpret bounds - a conversion to a half rounds to nearest or toward zero, at every level")
{
    // EVAL-96: the target's rounding, D3D's toward zero or the device's on vulkan; the interpreter's value is nearest
    for (auto const level : {sgl::check::float_level::fast, sgl::check::float_level::ieee})
    {
        auto const r = run_bounded("    io.output[0] = (io.input[0] as half) as float\n", floats(0.3f), 1, level);
        CHECK(r.value(0) == 0.300048828125f);
        CHECK(r.most(0) == 0.300048828125f);
        CHECK(r.least(0) == 0.2998046875f);
    }
    // a value a half holds converts to itself either way
    auto const exact = run_bounded("    io.output[0] = (io.input[0] as half) as float\n", floats(0.25f), 1);
    CHECK(exact.is_exact(0));
}

TEST("sgl interpret bounds - a conversion to a half may keep a float's precision where its level may contract")
{
    // 0.2999 rounds to 0.2998046875 either way, so only the unrounded float lies beyond the halves' range
    for (auto const level : {sgl::check::float_level::fast, sgl::check::float_level::specials})
    {
        auto const r = run_bounded("    io.output[0] = (io.input[0] as half) as float\n", floats(0.2999f), 1, level);
        CHECK(r.value(0) == 0.2998046875f);
        CHECK(r.least(0) == 0.2998046875f);
        CHECK(r.most(0) == 0.2999f);
    }
    for (auto const level : {sgl::check::float_level::precise, sgl::check::float_level::ieee})
        CHECK(run_bounded("    io.output[0] = (io.input[0] as half) as float\n", floats(0.2999f), 1, level).is_exact(0));
}

TEST("sgl interpret bounds - a half a builtin rounds once from the f64 bounds the call by its value, at every level")
{
    // sin, exp and fma of a half give the half itself, rounded once (EVAL-153, EVAL-146), not a float to round again
    auto const body = "    let h = io.input[0] as half\n"
                      "    io.output[0] = sin(h) as float\n"
                      "    io.output[1] = exp(h) as float\n"
                      "    io.output[2] = fma(h, h, -h) as float\n";
    for (auto const level : {sgl::check::float_level::fast, sgl::check::float_level::ieee})
    {
        auto const r = run_bounded(body, floats(0.5f), 3, level);
        CHECK(r.value(0) == 0.4794921875f);
        CHECK(r.value(1) == 1.6484375f);
        CHECK(r.value(2) == -0.25f);
        // at .fast a target may keep the half at a float's precision, which gives the float the same function rounds
        // to: sin(0.5)'s and exp(0.5)'s, beyond the half's value; at .ieee the half is the one value
        if (level == sgl::check::float_level::fast)
        {
            CHECK(r.holds(0, cc::bit_cast<f32>(0x3ef5'7744u))).dump("least", r.least(0)).dump("most", r.most(0));
            CHECK(r.holds(1, cc::bit_cast<f32>(0x3fd3'094cu))).dump("least", r.least(1)).dump("most", r.most(1));
        }
        else
            for (auto const i : {0, 1, 2})
                CHECK(r.is_exact(i)).dump("i", i);
        // a half's bits read as a float's would be a denormal near 0, which no range of these may reach
        for (auto const i : {0, 1, 2})
            CHECK((r.is_exact(i)
                   || (r.holds(i, r.value(i)) && r.value(i) - r.least(i) < 0.01f && r.most(i) - r.value(i) < 0.01f)))
                .dump("level", u8(level))
                .dump("i", i)
                .dump("least", r.least(i))
                .dump("most", r.most(i));
    }
}

TEST("sgl interpret bounds - a float product may be left unrounded, as a contraction keeps it, above precise alone")
{
    auto const body = "    io.output[0] = io.input[0] * io.input[1]\n"
                      "    io.output[1] = io.input[0] + io.input[1]\n"
                      "    io.output[2] = io.input[2] * io.input[3]\n";
    auto const fast = run_bounded(body, floats(1.1f, 3.3f, 2.0f, 3.0f), 3);
    auto const product = f64(1.1f) * f64(3.3f);
    CHECK(fast.holds(0, 1.1f * 3.3f));
    CHECK(f64(fast.least(0)) <= product);
    CHECK(f64(fast.most(0)) >= product);
    CHECK(fast.least(0) < fast.most(0));
    // a sum is rounded once on every GPU, and its operands are exact here
    CHECK(fast.is_exact(1));
    // a product a float holds exactly has nothing to keep unrounded
    CHECK(fast.is_exact(2));

    auto const precise = run_bounded(body, floats(1.1f, 3.3f, 2.0f, 3.0f), 3, sgl::check::float_level::precise);
    CHECK(precise.is_exact(0));
}

TEST("sgl interpret bounds - a quotient may be computed through its divisor's reciprocal, above precise alone")
{
    // half_math.sgl's x / 3.0 on RADV, which multiplies by the float nearest a third
    auto const x = cc::bit_cast<f32>(0xbf1f'5056u);
    auto const through = x * (1.0f / 3.0f);
    REQUIRE(through != x / 3.0f);
    for (auto const level : {sgl::check::float_level::fast, sgl::check::float_level::specials})
    {
        auto const r = run_bounded("    io.output[0] = io.input[0] / 3.0\n", floats(x), 1, level);
        CHECK(r.value(0) == x / 3.0f);
        CHECK(r.holds(0, through));
    }
    CHECK(
        run_bounded("    io.output[0] = io.input[0] / 3.0\n", floats(x), 1, sgl::check::float_level::precise).is_exact(0));
}

TEST("sgl interpret bounds - a denormal may flush to zero, except at ieee")
{
    auto const body = "    io.output[0] = io.input[0] * io.input[1]\n";
    auto const precise = run_bounded(body, floats(1e-20f, 1e-20f), 1, sgl::check::float_level::precise);
    CHECK(precise.value(0) != 0.0f);
    CHECK(precise.holds(0, 0.0f));
    auto const ieee = run_bounded(body, floats(1e-20f, 1e-20f), 1, sgl::check::float_level::ieee);
    CHECK(ieee.is_exact(0));
}

TEST("sgl interpret bounds - a range carries through every operation after it")
{
    // the product's range, which reaches its exact value, scaled by 4 and offset
    auto const r = run_bounded("    io.output[0] = io.input[0] * io.input[1] * 4.0 + 1.0\n", floats(1.1f, 3.3f), 1);
    auto const exact = f64(1.1f) * f64(3.3f) * 4.0 + 1.0;
    CHECK(r.holds(0, 1.1f * 3.3f * 4.0f + 1.0f));
    CHECK(f64(r.least(0)) <= exact);
    CHECK(f64(r.most(0)) >= exact);
    CHECK(r.least(0) < r.most(0));
    CHECK(r.most(0) - r.least(0) < 1e-5f);
}

TEST("sgl interpret bounds - a branch on a comparison the range leaves open is run both ways, and their stores joined")
{
    // a GPU may keep 1.1 * 3.3 unrounded, which is no float, so whether it is the rounded product is open
    auto const body = "    let p = io.input[0] * io.input[1]\n"
                      "    io.output[0] = p\n"
                      "    if p != io.input[2]:\n"
                      "        io.output[1] = 1.0\n"
                      "    io.output[2] = 2.0\n";
    auto const r = run_bounded(body, floats(1.1f, 3.3f, 1.1f * 3.3f), 3);
    CHECK(!r.is_exact(0));
    CHECK(r.least(0) > -1.0f);
    // the exact way stores nothing there, and the other stores 1
    CHECK(r.holds(1, 0.0f));
    CHECK(r.holds(1, 1.0f));
    CHECK(r.is_exact(2));
}

TEST("sgl interpret bounds - an index the range leaves open makes what follows unbounded")
{
    // the product's range spans dozens of integers once scaled, so which element is stored to is open
    auto const body = "    let p = io.input[0] * io.input[1] * 100000000.0\n"
                      "    io.output[int(p) & 1] = 1.0\n"
                      "    io.output[2] = 2.0\n";
    auto const r = run_bounded(body, floats(1.1f, 3.3f), 3);
    CHECK(r.least(2) < -3.4e38f);
    CHECK(r.most(2) > 3.4e38f);
}

TEST("sgl interpret bounds - a branch the range decides one way leaves what follows bounded")
{
    auto const body = "    let p = io.input[0] * io.input[1]\n"
                      "    if p > 1.0:\n"
                      "        io.output[0] = 1.0\n"
                      "    io.output[1] = 2.0\n";
    auto const r = run_bounded(body, floats(1.1f, 3.3f), 2);
    CHECK(r.value(0) == 1.0f);
    CHECK(r.is_exact(0));
    CHECK(r.is_exact(1));
}

TEST("sgl interpret bounds - a value compared with itself is decided, since a GPU computes it once")
{
    auto const body = "    let p = io.input[0] * io.input[1]\n"
                      "    let q = p\n"
                      "    if p < q or p != q:\n"
                      "        io.output[0] = 1.0\n"
                      "    io.output[1] = 2.0\n";
    auto const r = run_bounded(body, floats(1.1f, 3.3f), 2);
    CHECK(r.value(0) == 0.0f);
    CHECK(r.is_exact(1));
}

TEST("sgl interpret bounds - a range stored into a buffer is read back with it by the next run")
{
    auto output = cc::pinned_data<byte>::create_filled(8, byte(0));
    auto bounds = cc::pinned_data<f32>::create_filled(4, k_nan);
    auto const bindings = sgl::check::driver_bindings{
        .groups = {{.name = "io",
                    .members = {{.name = "input", .bytes = floats(1.1f, 3.3f)},
                                {.name = "output", .mutable_bytes = output, .bounds = bounds}}}}};
    auto const limits = sgl::check::run_limits{.bounds_floats = true};
    auto const header = cc::string("binding io:\n    input: buffer[float]\n    output: mut buffer[float]\n");
    CHECK(driven_failures_of(header + "test {io}:\n    io.output[0] = io.input[0] * io.input[1]\n    true\n", bindings,
                             limits)
          == "");
    auto const least = bounds[0];
    auto const most = bounds[1];
    CHECK(least < most);
    CHECK(driven_failures_of(header + "test {io}:\n    io.output[1] = io.output[0] + 0.0\n    true\n", bindings, limits)
          == "");
    CHECK(bounds[2] == least);
    CHECK(bounds[3] == most);
    // the first element, which the second run did not store to, keeps its range
    CHECK(bounds[0] == least);
}

TEST("sgl interpret bounds - a run that does not bound gives no range")
{
    auto output = cc::pinned_data<byte>::create_filled(4, byte(0));
    auto bounds = cc::pinned_data<f32>::create_filled(2, k_nan);
    auto const bindings = sgl::check::driver_bindings{
        .groups = {{.name = "io",
                    .members = {{.name = "input", .bytes = floats(1.1f, 3.3f)},
                                {.name = "output", .mutable_bytes = output, .bounds = bounds}}}}};
    CHECK(driven_failures_of("binding io:\n    input: buffer[float]\n    output: mut buffer[float]\n"
                             "test {io}:\n    io.output[0] = io.input[0] * io.input[1]\n    true\n",
                             bindings)
          == "");
    CHECK(float_at(output, 0) == 1.1f * 3.3f);
    CHECK(bounds[0] != bounds[0]);
}

TEST("sgl interpret bounds - a sum of three terms may be added in any order, above precise alone")
{
    // in a float, 1e8 + 1 is 1e8, so the order written gives 0 and the order 1 + (1e8 - 1e8) gives 1
    auto const body = "    let x = io.input[0]\n"
                      "    let y = io.input[1]\n"
                      "    let s = x + y\n"
                      "    io.output[0] = s - x\n"
                      "    io.output[1] = x + y\n";
    auto const fast = run_bounded(body, floats(1e8f, 1.0f), 2);
    CHECK(fast.value(0) == 0.0f);
    CHECK(fast.holds(0, 0.0f));
    CHECK(fast.holds(0, 1.0f));
    // two terms add in one order alone
    CHECK(fast.is_exact(1));

    auto const precise = run_bounded(body, floats(1e8f, 1.0f), 2, sgl::check::float_level::precise);
    CHECK(precise.is_exact(0));
}

TEST("sgl interpret bounds - a dot product may round each step in any order, at every level")
{
    // 1e8 * 1 + 1 * 1 - 1e8 * 1: the order written cancels to 0, rounding after the first sum; exactly it is 1
    auto const body = "    let p = float3(io.input[0], io.input[1], -io.input[0])\n"
                      "    io.output[0] = dot(p, float3(1.0, 1.0, 1.0))\n";
    for (auto const level : {sgl::check::float_level::fast, sgl::check::float_level::ieee})
    {
        auto const r = run_bounded(body, floats(1e8f, 1.0f), 1, level);
        CHECK(r.holds(0, 0.0f));
        CHECK(r.holds(0, 1.0f));
        // the exact sum within γ(3) of the order the evaluator took, and every order within γ(3) of it: 2 γ(3) Σ|terms| either way
        CHECK(r.most(0) - r.least(0) < 4.0f * 3.0f * 2e8f / 16777216.0f * 1.01f);
    }
}

TEST("sgl interpret bounds - a float remainder is exact, and its range is what each level lets a target write")
{
    // EVAL-83: 7 % 7 is 0 exactly, which the interpreter gives; a GPU whose division rounds 7 / 7 below 1 gives 7
    constexpr auto body = "    io.output[0] = io.input[0] % io.input[1]\n";
    for (auto const level : {sgl::check::float_level::fast, sgl::check::float_level::specials})
    {
        auto const r = run_bounded(body, floats(7.0f, 7.0f), 1, level);
        CHECK(r.value(0) == 0.0f);
        // the formula's rounded steps: a divisor either way from a 2.5-ULP division, the divisor itself included,
        // and the dividend's rounding, within a reach of three divisors
        CHECK(r.holds(0, 7.0f));
        CHECK(r.holds(0, -7.0f));
        CHECK(r.holds(0, 21.0f));
        CHECK(!r.holds(0, 21.01f));
    }
    // `.precise` is exact while the quotient stays below 2^22, and `.ieee` always
    for (auto const level : {sgl::check::float_level::precise, sgl::check::float_level::ieee})
    {
        auto const r = run_bounded(body, floats(7.0f, 7.0f), 1, level);
        CHECK(r.value(0) == 0.0f);
        CHECK(r.is_exact(0));
    }
}

TEST("sgl interpret bounds - a float remainder of a quotient past 2^22 has no bound below ieee, and is exact at ieee")
{
    constexpr auto body = "    io.output[0] = io.input[0] % io.input[1]\n";
    // 3e6 / 1 is below 2^22, so `.precise` is exact; 5e6 / 1 is past it, where a 2.5-ULP division may miss by two
    CHECK(run_bounded(body, floats(3e6f, 1.0f), 1, sgl::check::float_level::precise).is_exact(0));
    auto const past = run_bounded(body, floats(5e6f, 1.0f), 1, sgl::check::float_level::precise);
    CHECK(past.value(0) == 0.0f);
    CHECK(past.holds(0, 1e30f));
    CHECK(run_bounded(body, floats(5e6f, 1.0f), 1, sgl::check::float_level::fast).holds(0, -1e30f));
    // a divisor below 2^-102 makes Dekker's partial products denormals, which `.precise` may flush
    CHECK(run_bounded(body, floats(0x1p-90f, 0x1p-110f), 1, sgl::check::float_level::precise).holds(0, 1e30f));
    CHECK(run_bounded(body, floats(0x1p-90f, 0x1p-110f), 1, sgl::check::float_level::ieee).is_exact(0));
    // 1e9 % 3 is 1 exactly, 1e9 being 333333333 * 3 + 1
    auto const precise = run_bounded(body, floats(1e9f, 3.0f), 1, sgl::check::float_level::precise);
    CHECK(precise.value(0) == 1.0f);
    CHECK(precise.holds(0, -1e30f));
    CHECK(precise.holds(0, 1e30f));
    auto const ieee = run_bounded(body, floats(1e9f, 3.0f), 1, sgl::check::float_level::ieee);
    CHECK(ieee.value(0) == 1.0f);
    CHECK(ieee.is_exact(0));
}
