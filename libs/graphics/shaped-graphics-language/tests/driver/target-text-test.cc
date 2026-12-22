#include <clean-core/string/format.hh>
#include <nexus/test.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>
#include <shaped-graphics-language/driver/test_source.hh>
#include <shaped-graphics-language/emit/emit.hh>

using sgl::emit::target;

// CHK-427: a function's body may be a target's own text, a tagged string such as `"hlsl`, one per language.

namespace
{
constexpr cc::string_view k_rsqrt = "binding work:\n"
                                    "    values: mut buffer[float]\n"
                                    "\n"
                                    "fun fast_rsqrt(x: float) -> float:\n"
                                    "    const if target_language == .hlsl:\n"
                                    "        \"hlsl\n"
                                    "            $result = rsqrt($x);\n"
                                    "        \"\n"
                                    "    else if target_api == .metal:\n"
                                    "        \"msl\n"
                                    "            $result = metal::fast::rsqrt($x);\n"
                                    "        \"\n"
                                    "    else:\n"
                                    "        return 1.0 / sqrt(x)\n"
                                    "\n"
                                    "@compute(64) fun main_cs(@thread_id id: int3){work}:\n"
                                    "    work.values[id.x] = fast_rsqrt(work.values[id.x] + 1.0)\n";

constexpr cc::string_view k_atomic = "binding work:\n"
                                     "    sum: mut buffer[atomic[float]]\n"
                                     "\n"
                                     "fun add_native(a: mut atomic[float], v: float) -> float:\n"
                                     "    const if has(.float_atomic_add) and target_api == .metal:\n"
                                     "        \"msl\n"
                                     "            $result = atomic_fetch_add_explicit(&$a, $v, memory_order_relaxed);\n"
                                     "        \"\n"
                                     "    else:\n"
                                     "        return a.add(v)\n"
                                     "\n"
                                     "@compute(64) fun main_cs(@thread_id id: int3){work}:\n"
                                     "    add_native(mut work.sum[0], 1.0)\n";

cc::result<sgl::emitted_source, cc::string> compiled(cc::string_view source, target t, sgl::check::feature_set device = {})
{
    return sgl::compile_to_text({.source = source, .entry_point = "main_cs", .target = t, .device_features = device});
}

/// The diagnostics a source reports when its tests run, which is where a body's rules are judged.
cc::string reports_of(cc::string_view source)
{
    auto const tested = sgl::test_source(source, "<target-text>");
    return tested.errors;
}
} // namespace

TEST("sgl target text - each target writes its own text, with each placeholder the argument it names")
{
    auto const hlsl = compiled(k_rsqrt, target::hlsl_dx12);
    auto const msl = compiled(k_rsqrt, target::msl);
    auto const wgsl = compiled(k_rsqrt, target::wgsl);
    REQUIRE(hlsl.has_value());
    REQUIRE(msl.has_value());
    REQUIRE(wgsl.has_value());
    CHECK(hlsl.value().text.contains("float fast_rsqrt_text;\n"));
    CHECK(hlsl.value().text.contains("fast_rsqrt_text = rsqrt(x);\n"));
    CHECK(msl.value().text.contains("fast_rsqrt_text = metal::fast::rsqrt(x);\n"));
    // a target without a body of its own takes the SGL one
    CHECK(wgsl.value().text.contains("1.0 / sqrt(x)"));
    CHECK(!wgsl.value().text.contains("fast_rsqrt_text"));
}

TEST("sgl target text - a parameter of an atomic hands the text the place the call named")
{
    auto const native = compiled(k_atomic, target::msl,
                                 []
                                 {
                                     auto f = sgl::check::feature_set();
                                     f.set(sgl::check::feature::float_atomic_add);
                                     return f;
                                 }());
    auto const loop = compiled(k_atomic, target::msl);
    REQUIRE(native.has_value());
    REQUIRE(loop.has_value());
    CHECK(native.value().text.contains("atomic_fetch_add_explicit(&work_sum[0], 1.0, memory_order_relaxed);"));
    CHECK(loop.value().text.contains("atomic_compare_exchange_weak_explicit"));
    // the footprint reads the call against its function's parameters, so the atomic's buffer is written
    CHECK(sgl::check::footprint_text(native.value().footprint) == "work.sum: read write");
}

namespace
{
constexpr cc::string_view k_buffers = "binding work:\n"
                                      "    values: buffer[float]\n"
                                      "    sums: mut buffer[float]\n"
                                      "\n"
                                      "fun load_twice(b: buffer[float], i: int) -> float:\n"
                                      "    const if target_language == .hlsl:\n"
                                      "        \"hlsl\n"
                                      "            $result = $b[$i] + $b.Load($i);\n"
                                      "        \"\n"
                                      "    else:\n"
                                      "        return b[i] * 2.0\n"
                                      "\n"
                                      "fun store(b: mut buffer[float], i: int, v: float):\n"
                                      "    const if target_language == .hlsl:\n"
                                      "        \"hlsl\n"
                                      "            float stored = $v;\n"
                                      "\n"
                                      "            $b[$i] = stored;\n"
                                      "        \"\n"
                                      "    else:\n"
                                      "        b[i] = v\n"
                                      "\n"
                                      "@compute(64) fun main_cs(@thread_id id: int3){work}:\n"
                                      "    store(work.sums, id.x, load_twice(work.values, id.x))\n";
} // namespace

TEST("sgl target text - a buffer parameter hands the text the member the call named, and the footprint its access")
{
    auto const hlsl = compiled(k_buffers, target::hlsl_dx12);
    REQUIRE(hlsl.has_value());
    CHECK(hlsl.value().text.contains("load_twice_text = work_values[id.x] + work_values.Load(id.x);\n"));
    CHECK(hlsl.value().text.contains("work_sums[i_1] = stored;\n"));
    // the text may read what it is handed `mut` as well as write it, whatever the SGL branch does
    CHECK(sgl::check::footprint_text(hlsl.value().footprint) == "work.values: read, work.sums: read write");
}

TEST("sgl target text - each line of a body's text names its own line of the source, which DXC's errors then name")
{
    auto const hlsl = sgl::compile_to_text({.source = k_buffers,
                                            .source_name = "buffers.sgl",
                                            .entry_point = "main_cs",
                                            .target = target::hlsl_dx12,
                                            .line_directives = true});
    REQUIRE(hlsl.has_value());
    auto const& text = hlsl.value().text;
    CHECK(text.contains("#line 8 \"buffers.sgl\"\n    load_twice_text = work_values[id.x] + "
                        "work_values.Load(id.x);\n"));
    // an empty line of the text keeps the count, so the line after it is the source's
    CHECK(text.contains("#line 16 \"buffers.sgl\"\n    float stored = v;\n\n    work_sums[i_1] = stored;\n"));
    // after the text the statement's lines name the statement's line again
    CHECK(text.contains("work_values.Load(id.x);\n#line 7 \"buffers.sgl\"\n    v = load_twice_text;\n"));
}

TEST("sgl target text - a run of tagged strings is one body, one per language, of which a target writes its own")
{
    constexpr auto source = "binding work:\n"
                            "    values: mut buffer[float]\n"
                            "\n"
                            "fun touch(i: int):\n"
                            "    \"hlsl\n"
                            "        work_values[$i] = 7.0f;\n"
                            "    \"\n"
                            "    \"msl\n"
                            "        work_values[$i] = 8.0f;\n"
                            "    \"\n"
                            "\n"
                            "@compute(64) fun main_cs(@thread_id id: int3){work}:\n"
                            "    touch(id.x)\n";
    auto const hlsl = compiled(source, target::hlsl_vulkan);
    auto const msl = compiled(source, target::msl);
    auto const wgsl = compiled(source, target::wgsl);
    REQUIRE(hlsl.has_value());
    REQUIRE(msl.has_value());
    CHECK(hlsl.value().text.contains("work_values[id.x] = 7.0f;\n"));
    CHECK(msl.value().text.contains("work_values[id.x] = 8.0f;\n"));
    // a void body is a statement of its own, with nothing left behind it
    CHECK(!hlsl.value().text.contains(";;"));
    // a target with no body in its language is refused, never given another's
    REQUIRE(wgsl.has_error());
    CHECK(wgsl.error().contains("invalid-target-text"));
    CHECK(wgsl.error().contains("touch has no body in wgsl"));
}

TEST("sgl target text - a test runs no target's text, so it reaches only an SGL branch")
{
    constexpr auto fallback = "fun twice(x: float) -> float:\n"
                              "    const if target_language == .hlsl:\n"
                              "        \"hlsl\n"
                              "            $result = 2.0 * $x;\n"
                              "        \"\n"
                              "    else:\n"
                              "        return x + x\n"
                              "\n"
                              "test twice(1.5) == 3.0\n";
    CHECK(reports_of(fallback) == "");

    constexpr auto text_only = "fun twice(x: float) -> float:\n"
                               "    \"hlsl\n"
                               "        $result = 2.0 * $x;\n"
                               "    \"\n"
                               "\n"
                               "test twice(1.5) == 3.0\n";
    CHECK(reports_of(text_only).contains("invalid-target-text"));
    CHECK(reports_of(text_only).contains("a test reaches twice"));
}

TEST("sgl target text - a body's text stands where a body does, in a language a target writes, naming parameters")
{
    // beside SGL in one body
    CHECK(reports_of("fun f(x: float) -> float:\n"
                     "    let y = x\n"
                     "    \"hlsl\n"
                     "        $result = $x;\n"
                     "    \"\n")
              .contains("stands only as a function's whole body"));
    // a language no target writes
    CHECK(reports_of("fun f(x: float) -> float:\n"
                     "    \"glsl\n"
                     "        $result = $x;\n"
                     "    \"\n")
              .contains("glsl names no language a target writes"));
    // two bodies in one language
    CHECK(reports_of("fun f(x: float) -> float:\n"
                     "    \"hlsl\n"
                     "        $result = $x;\n"
                     "    \"\n"
                     "    \"hlsl\n"
                     "        $result = -$x;\n"
                     "    \"\n")
              .contains("f has a second body in hlsl"));
    // a placeholder naming nothing
    CHECK(reports_of("fun f(x: float) -> float:\n"
                     "    \"hlsl\n"
                     "        $result = $nope;\n"
                     "    \"\n")
              .contains("$nope names no parameter of f"));
    // `$p.y` is the target's member of the argument, which is written as a primary
    auto const member = sgl::compile_to_text({.source = "binding work:\n"
                                                        "    values: mut buffer[float]\n"
                                                        "\n"
                                                        "fun f(p: float2) -> float:\n"
                                                        "    \"hlsl\n"
                                                        "        $result = $p.y;\n"
                                                        "    \"\n"
                                                        "\n"
                                                        "@compute(64) fun main_cs(@thread_id id: int3){work}:\n"
                                                        "    work.values[id.x] = f(float2(1.0, work.values[0]))\n",
                                              .entry_point = "main_cs",
                                              .target = target::hlsl_dx12});
    REQUIRE(member.has_value());
    CHECK(member.value().text.contains(".y;"));
    CHECK(reports_of("fun f(p: float2) -> float:\n"
                     "    \"hlsl\n"
                     "        $result = $p.y;\n"
                     "    \"\n")
          == "");
    // `$result` is exactly where there is a result
    CHECK(reports_of("fun f(x: float):\n"
                     "    \"hlsl\n"
                     "        $result = $x;\n"
                     "    \"\n")
              .contains("f gives nothing, so its text has no `$result`"));
    CHECK(reports_of("fun f(x: float) -> float:\n"
                     "    \"hlsl\n"
                     "        float y = $x;\n"
                     "    \"\n")
              .contains("f gives a float, which its hlsl text assigns to `$result`"));
    CHECK(reports_of("fun f(result: float) -> float:\n"
                     "    \"hlsl\n"
                     "        $result = 1.0;\n"
                     "    \"\n")
              .contains("no parameter of it is named result"));
}

TEST("sgl target text - a file's preamble is written once ahead of an entry point that writes a body of that file")
{
    constexpr auto source = "\"hlsl\n"
                            "    float doubled_spirv(float x);\n"
                            "\"\n"
                            "\n"
                            "binding work:\n"
                            "    values: mut buffer[float]\n"
                            "\n"
                            "fun twice(x: float) -> float:\n"
                            "    const if target_api == .vulkan:\n"
                            "        \"hlsl\n"
                            "            $result = $x * 2.0;\n"
                            "        \"\n"
                            "    else:\n"
                            "        return x + x\n"
                            "\n"
                            "@compute(64) fun main_cs(@thread_id id: int3){work}:\n"
                            "    work.values[id.x] = twice(twice(work.values[id.x]))\n";
    auto const vulkan = compiled(source, target::hlsl_vulkan);
    auto const dx12 = compiled(source, target::hlsl_dx12);
    REQUIRE(vulkan.has_value());
    REQUIRE(dx12.has_value());
    auto const& text = vulkan.value().text;
    auto const at = text.find("float doubled_spirv(float x);\n");
    REQUIRE(at >= 0);
    // once, whatever number of calls reach the file's bodies, and ahead of the entry point
    CHECK(!cc::string_view(text).subview(at + 1).contains("float doubled_spirv"));
    CHECK(at < text.find("void main_cs"));
    // a compile that writes none of the file's text writes none of its preamble
    CHECK(!dx12.value().text.contains("doubled_spirv"));
}

TEST("sgl target text - a file-scope const if writes the preambles of the branch the compile takes (CHK-529)")
{
    constexpr auto source = "const if target_api == .vulkan:\n"
                            "    \"hlsl\n"
                            "        float only_vulkan(float x);\n"
                            "    \"\n"
                            "else if has(.subgroups):\n"
                            "    \"hlsl\n"
                            "        float with_subgroups(float x);\n"
                            "    \"\n"
                            "    const if target_api == .dx12:\n"
                            "        \"hlsl\n"
                            "            float dx12_with_subgroups(float x);\n"
                            "        \"\n"
                            "else:\n"
                            "    \"hlsl\n"
                            "        float neither(float x);\n"
                            "    \"\n"
                            "\n"
                            "binding work:\n"
                            "    values: mut buffer[float]\n"
                            "\n"
                            "fun twice(x: float) -> float:\n"
                            "    \"hlsl\n"
                            "        $result = $x * 2.0;\n"
                            "    \"\n"
                            "\n"
                            "@compute(64) fun main_cs(@thread_id id: int3){work}:\n"
                            "    work.values[id.x] = twice(work.values[id.x])\n";
    auto const text_of = [&](target t, sgl::check::feature_set device)
    {
        auto const e
            = sgl::compile_to_text({.source = source, .entry_point = "main_cs", .target = t, .device_features = device});
        REQUIRE(e.has_value()).dump("error", e.has_error() ? e.error() : cc::string());
        return cc::string(e.value().text);
    };
    auto const vulkan = text_of(target::hlsl_vulkan, sgl::check::feature::subgroups);
    CHECK(vulkan.contains("float only_vulkan(float x);"));
    CHECK(!vulkan.contains("with_subgroups"));
    CHECK(!vulkan.contains("neither"));
    auto const dx12 = text_of(target::hlsl_dx12, sgl::check::feature::subgroups);
    CHECK(!dx12.contains("only_vulkan"));
    CHECK(dx12.contains("float with_subgroups(float x);"));
    CHECK(dx12.contains("float dx12_with_subgroups(float x);"));
    CHECK(!dx12.contains("neither"));
    auto const plain = text_of(target::hlsl_dx12, {});
    CHECK(plain.contains("float neither(float x);"));
    CHECK(!plain.contains("with_subgroups"));
}

TEST("sgl target text - a file-scope const if holds preambles alone (CHK-529)")
{
    CHECK(reports_of("const if target_api == .vulkan:\n"
                     "    const k = 1\n")
              .contains("a file-scope const if holds preambles alone"));
}

TEST("sgl target text - a preamble is in a language a target writes, and has no placeholder")
{
    CHECK(reports_of("\"glsl\n"
                     "    float f();\n"
                     "\"\n")
              .contains("glsl names no language a target writes"));
    CHECK(reports_of("\"hlsl\n"
                     "    float f($x);\n"
                     "\"\n")
              .contains("a preamble belongs to no call, so it has no placeholder"));
}

namespace
{
/// A source whose entry point runs `before`, branches on `condition`, then calls `call` under the branch.
cc::string branching_on(cc::string_view functions,
                        cc::string_view condition,
                        cc::string_view call,
                        cc::string_view before = "let lane = 0")
{
    return cc::format("binding work:\n"
                      "    values: mut buffer[float]\n"
                      "\n"
                      "{}\n"
                      "@compute(64) fun main_cs(@thread_id id: int3){{work}}:\n"
                      "    {}\n"
                      "    if {}:\n"
                      "        work.values[lane] = {}\n",
                      functions, before, condition, call);
}

constexpr cc::string_view k_lane_functions = "@subgroup @pure fun lane_sum(x: float) -> float:\n"
                                             "    \"hlsl\n"
                                             "        $result = WaveActiveSum($x);\n"
                                             "    \"\n"
                                             "\n"
                                             "fun lane_index() -> int:\n"
                                             "    \"hlsl\n"
                                             "        $result = WaveGetLaneIndex();\n"
                                             "    \"\n"
                                             "\n"
                                             "@pure fun doubled(x: int) -> int:\n"
                                             "    \"hlsl\n"
                                             "        $result = 2 * $x;\n"
                                             "    \"\n"
                                             "\n"
                                             "fun read_lane(i: mut int):\n"
                                             "    \"hlsl\n"
                                             "        $i = WaveGetLaneIndex();\n"
                                             "    \"\n";
} // namespace

TEST("sgl target text - a body's declaration says what its text asks of the control flow, and what it gives")
{
    auto const uniform = compiled(branching_on(k_lane_functions, "doubled(3) > 4", "lane_sum(1.0)"), target::hlsl_dx12);
    CHECK(uniform.has_value());
    // CHK-431: `@subgroup` needs every invocation of the subgroup to reach the call
    auto const varying = compiled(branching_on(k_lane_functions, "id.x > 4", "lane_sum(1.0)"), target::hlsl_dx12);
    REQUIRE(varying.has_error());
    CHECK(varying.error().contains("non-uniform-control-flow"));
    CHECK(varying.error().contains("lane_sum exchanges values within the subgroup"));
    // without `@pure`, what a text gives is unproven, and so is what it writes through a `mut` parameter
    auto const unproven
        = compiled(branching_on(k_lane_functions, "lane_index() > 4", "lane_sum(1.0)"), target::hlsl_dx12);
    REQUIRE(unproven.has_error());
    CHECK(unproven.error().contains("lane_index gave, whose body is a target's text"));
    auto const written = compiled(
        branching_on(k_lane_functions, "lane > 4", "lane_sum(1.0)", "let mut lane = 0\n    read_lane(mut lane)"),
        target::hlsl_dx12);
    CHECK(written.has_error());
    // `@pure` makes it follow its arguments, and a value of no effect, so it runs no matter where it was asked for
    auto const pure = compiled(branching_on(k_lane_functions, "doubled(id.x) > 4", "lane_sum(1.0)"), target::hlsl_dx12);
    REQUIRE(pure.has_error());
    CHECK(pure.error().contains("comes from the stage input id"));
}

TEST("sgl target text - @barrier, @subgroup and @derivatives declare what a body in a target's text does")
{
    // a body in SGL says what it does itself
    CHECK(reports_of("@subgroup fun f(x: float) -> float => x\n\ntest f(1.0) == 1.0\n")
              .contains("@subgroup on a function whose body is SGL"));
    // a barrier is an effect
    CHECK(reports_of("@barrier @pure fun f():\n    \"hlsl\n        GroupMemoryBarrierWithGroupSync();\n    \"\n")
              .contains("a @barrier function is never @pure"));
    // `@barrier` needs the whole workgroup to reach it
    auto const fence = compiled(branching_on("@barrier fun fence():\n"
                                             "    \"hlsl\n"
                                             "        GroupMemoryBarrierWithGroupSync();\n"
                                             "    \"\n"
                                             "\n"
                                             "fun one() -> float:\n"
                                             "    fence()\n"
                                             "    return 1.0\n",
                                             "id.x > 4", "one()"),
                                target::hlsl_dx12);
    REQUIRE(fence.has_error());
    CHECK(fence.error().contains("fence waits for every thread of the workgroup"));
}

TEST("sgl target text - a body's text under has(.f) uses f, which is what the compile asks of the device")
{
    constexpr auto source = "binding work:\n"
                            "    values: mut buffer[float]\n"
                            "\n"
                            "fun scaled(x: float) -> float:\n"
                            "    const if has(.subgroups):\n"
                            "        \"hlsl\n"
                            "            $result = WaveActiveSum($x);\n"
                            "        \"\n"
                            "    else:\n"
                            "        return x\n"
                            "\n"
                            "@compute(64) fun main_cs(@thread_id id: int3){work}:\n"
                            "    work.values[id.x] = scaled(work.values[id.x])\n";
    auto device = sgl::check::feature_set();
    device.set(sgl::check::feature::subgroups);
    auto const with = compiled(source, target::hlsl_dx12, device);
    auto const without = compiled(source, target::hlsl_dx12);
    REQUIRE(with.has_value());
    REQUIRE(without.has_value());
    CHECK(with.value().features.has(sgl::check::feature::subgroups));
    CHECK(!without.value().features.has(sgl::check::feature::subgroups));
}

TEST("sgl target text - maybe_reorder asks shader execution reordering of the device that has it")
{
    constexpr auto source = "require raytracing_pipeline\n"
                            "\n"
                            "binding work:\n"
                            "    values: mut buffer[float]\n"
                            "\n"
                            "@raygen fun main_cs(@launch_id id: int3){work}:\n"
                            "    maybe_reorder(id.x as uint, 1)\n"
                            "    work.values[id.x] = 1.0\n";
    auto device = sgl::check::feature_set();
    device.set(sgl::check::feature::shader_execution_reordering);
    auto const with = compiled(source, target::hlsl_dx12, device);
    REQUIRE(with.has_value());
    CHECK(with.value().text.contains("dx::MaybeReorderThread("));
    CHECK(with.value().features.has(sgl::check::feature::shader_execution_reordering));
    auto const without = compiled(source, target::hlsl_dx12);
    REQUIRE(without.has_value());
    CHECK(!without.value().text.contains("MaybeReorderThread"));
    CHECK(!without.value().features.has(sgl::check::feature::shader_execution_reordering));
}

TEST("sgl target text - vulkan reorders through SPIR-V's own instructions, which DXC lowers none of HLSL's to")
{
    // EMIT-225: a hit object is SPIR-V's type, each instruction a declared function, the payload handed over in a
    // variable of the ray-payload storage class
    constexpr auto source = "require raytracing_pipeline\n"
                            "\n"
                            "struct radiance:\n"
                            "    color: float\n"
                            "\n"
                            "rays rs:\n"
                            "    primary: radiance\n"
                            "\n"
                            "binding work:\n"
                            "    world: acceleration_structure[.triangles]\n"
                            "    values: mut buffer[float]\n"
                            "\n"
                            "@raygen fun main_cs(@launch_id id: int3){work}:\n"
                            "    maybe_reorder(id.x as uint, 1)\n"
                            "    let mut p = radiance(0.0)\n"
                            "    let r = ray(origin = pos3(0.0, 0.0, 0.0), direction = vec3(0.0, 0.0, 1.0))\n"
                            "    trace(work.world, r, rs.primary, mut p, reorder = id.y as uint, reorder_bits = 2)\n"
                            "    const if has(.shader_execution_reordering):\n"
                            "        let h = trace_hit(work.world, r, rs.primary, mut p)\n"
                            "        h.reorder()\n"
                            "        if h.is_hit => h.invoke(mut p)\n"
                            "    work.values[id.x] = p.color\n";
    auto device = sgl::check::feature_set();
    device.set(sgl::check::feature::shader_execution_reordering);
    auto const with = compiled(source, target::hlsl_vulkan, device);
    REQUIRE(with.has_value()).dump("error", with.has_error() ? cc::string(with.error()) : cc::string());
    auto const& text = with.value().text;
    CHECK(with.value().features.has(sgl::check::feature::shader_execution_reordering));
    CHECK(!text.contains("dx::"));
    CHECK(text.contains("[[vk::ext_storage_class(/* RayPayloadKHR */ 5338)]] static radiance "
                        "sgl_hit_payload_radiance;"));
    // SPIR-V forbids loading or storing a hit object, so its let names the trace's variable rather than copying it
    CHECK(!text.contains("vk::SpirvOpaqueType<5313> h = "));
    CHECK(!text.contains("= hit_object"));
    CHECK(text.contains("sgl_reorder_thread(uint(uint(id.x)), uint(1));"));
    CHECK(text.contains("sgl_hit_object_trace_reorder_execute("));
    CHECK(text.contains("sgl_hit_object_trace_ray("));
    CHECK(text.contains("sgl_hit_object_execute(hit_object"));
    // the payload's variable is declared once, though three calls hand a payload of its type over
    constexpr auto declaration = cc::string_view("static radiance sgl_hit_payload_radiance;");
    auto const first = cc::string_view(text).find(declaration);
    REQUIRE(first >= 0);
    CHECK(!cc::string_view(text).subview(first + 1).contains(declaration));

    auto const without = compiled(source, target::hlsl_vulkan);
    REQUIRE(without.has_value());
    CHECK(!without.value().text.contains("sgl_hit_object"));
    CHECK(!without.value().text.contains("sgl_reorder_thread"));
}

TEST("sgl target text - a hit object handed to a function is the trace's own variable, on vulkan")
{
    // EMIT-225: a parameter stands for the let it was handed, so no copy reaches DXC, loop and early return included
    constexpr auto source = "require raytracing_pipeline\n"
                            "\n"
                            "struct radiance:\n"
                            "    color: float\n"
                            "\n"
                            "rays rs:\n"
                            "    primary: radiance\n"
                            "\n"
                            "binding work:\n"
                            "    world: acceleration_structure[.triangles]\n"
                            "    values: mut buffer[float]\n"
                            "\n"
                            "fun total(x: hit_object, n: int) -> float:\n"
                            "    if n < 0:\n"
                            "        return 0.0\n"
                            "    let mut v = x.t\n"
                            "    for i in 0 ..< n:\n"
                            "        v += x.t\n"
                            "    return v\n"
                            "\n"
                            "@raygen fun main_cs(@launch_id id: int3){work}:\n"
                            "    let mut p = radiance(0.0)\n"
                            "    let r = ray(origin = pos3(0.0, 0.0, 0.0), direction = vec3(0.0, 0.0, 1.0))\n"
                            "    const if has(.shader_execution_reordering):\n"
                            "        let h = trace_hit(work.world, r, rs.primary, mut p)\n"
                            "        p.color = total(h, id.x)\n"
                            "    work.values[id.x] = p.color\n";
    auto device = sgl::check::feature_set();
    device.set(sgl::check::feature::shader_execution_reordering);
    auto const with = compiled(source, target::hlsl_vulkan, device);
    REQUIRE(with.has_value()).dump("error", with.has_error() ? cc::string(with.error()) : cc::string());
    auto const& text = with.value().text;
    CHECK(text.contains("vk::SpirvOpaqueType<5313> hit_object_1;"));
    CHECK(text.contains("sgl_hit_object_t(hit_object_1)"));
    CHECK(!text.contains("= hit_object"));
    CHECK(!text.contains("vk::SpirvOpaqueType<5313> x"));
    CHECK(!text.contains("dx::HitObject"));
}

TEST("sgl target text - a reordering trace takes its hint's bits from a named const")
{
    // CHK-433: the bits are checked as an expression like any other, so a name in them is flattened like one
    constexpr auto source
        = "require raytracing_pipeline\n"
          "\n"
          "const hint_bits = 2\n"
          "\n"
          "struct radiance:\n"
          "    color: float\n"
          "\n"
          "rays rs:\n"
          "    primary: radiance\n"
          "\n"
          "binding work:\n"
          "    world: acceleration_structure[.triangles]\n"
          "    values: mut buffer[float]\n"
          "\n"
          "@raygen fun main_cs(@launch_id id: int3){work}:\n"
          "    let mut p = radiance(0.0)\n"
          "    let r = ray(origin = pos3(0.0, 0.0, 0.0), direction = vec3(0.0, 0.0, 1.0))\n"
          "    trace(work.world, r, rs.primary, mut p, reorder = id.x as uint, reorder_bits = hint_bits)\n"
          "    work.values[id.x] = p.color\n";
    auto device = sgl::check::feature_set();
    device.set(sgl::check::feature::shader_execution_reordering);
    auto const with = compiled(source, target::hlsl_dx12, device);
    REQUIRE(with.has_value()).dump("error", with.has_error() ? cc::string(with.error()) : cc::string());
    CHECK(with.value().text.contains("dx::MaybeReorderThread("));
}

TEST("sgl target text - a dx12 ray query sees the opacity micromaps of a device that has them")
{
    // EMIT-184: no program names the feature; the compile states it for each query
    constexpr auto source = "require ray_query\n"
                            "\n"
                            "binding work:\n"
                            "    world: acceleration_structure[.triangles]\n"
                            "    values: mut buffer[float]\n"
                            "\n"
                            "@compute(64) fun main_cs(@thread_id id: int3){work}:\n"
                            "    let r = ray(origin = pos3(0.0, 0.0, 0.0), direction = vec3(0.0, 0.0, 1.0))\n"
                            "    work.values[id.x] = work.world.trace(r, c => hit_decision.ignore).t\n";
    auto device = sgl::check::feature_set();
    device.set(sgl::check::feature::opacity_micromap);
    auto const with = compiled(source, target::hlsl_dx12, device);
    REQUIRE(with.has_value());
    CHECK(with.value().text.contains(", RAYQUERY_FLAG_ALLOW_OPACITY_MICROMAPS>"));
    CHECK(with.value().features.has(sgl::check::feature::opacity_micromap));
    // forcing 2 states is Shader Model 6.9's name, so only a compile that sees micromaps writes it into the template
    auto const forced
        = cc::string_view("require ray_query\n"
                          "\n"
                          "binding work:\n"
                          "    world: acceleration_structure[.triangles]\n"
                          "    values: mut buffer[float]\n"
                          "\n"
                          "@compute(64) fun main_cs(@thread_id id: int3){work}:\n"
                          "    let r = ray(origin = pos3(0.0, 0.0, 0.0), direction = vec3(0.0, 0.0, 1.0))\n"
                          "    let flags = ray_flags.force_omm_2_state\n"
                          "    work.values[id.x] = work.world.trace(r, c => hit_decision.ignore, flags = flags).t\n");
    auto const forced_with = compiled(forced, target::hlsl_dx12, device);
    REQUIRE(forced_with.has_value());
    CHECK(forced_with.value().text.contains("RAY_FLAG_FORCE_OMM_2_STATE"));
    auto const forced_without = compiled(forced, target::hlsl_dx12);
    REQUIRE(forced_without.has_value());
    CHECK(!forced_without.value().text.contains("FORCE_OMM_2_STATE"));
    // and its trace forces no 2 states either, which DXC refuses without the query's flag and which means nothing there
    CHECK(forced_without.value().text.contains("TraceRayInline(work_world, (uint(1536) & ~1024u)"))
        .dump("text", forced_without.value().text);
    CHECK(forced_with.value().text.contains("TraceRayInline(work_world, uint(1536)")).dump("text", forced_with.value().text);
    // a device without them is asked for nothing
    auto const without = compiled(source, target::hlsl_dx12);
    REQUIRE(without.has_value());
    CHECK(!without.value().text.contains("OPACITY_MICROMAPS"));
    CHECK(!without.value().features.has(sgl::check::feature::opacity_micromap));
    // vulkan's HLSL goes through DXC too, which wants the flag before it takes a forced ray, and the SPIR-V capability
    auto const vulkan = compiled(forced, target::hlsl_vulkan, device);
    REQUIRE(vulkan.has_value());
    CHECK(vulkan.value().text.contains(", RAYQUERY_FLAG_ALLOW_OPACITY_MICROMAPS>"));
    CHECK(vulkan.value().text.contains("[[vk::ext_capability(5381)]]"));
    CHECK(vulkan.value().features.has(sgl::check::feature::opacity_micromap));
    // vulkan sees micromaps without the flag, and DXC takes minutes over either and can write invalid SPIR-V, so a
    // query not forced to 2 states carries neither
    auto const vulkan_plain = compiled(source, target::hlsl_vulkan, device);
    REQUIRE(vulkan_plain.has_value());
    CHECK(!vulkan_plain.value().text.contains("OPACITY_MICROMAPS"));
    CHECK(!vulkan_plain.value().text.contains("ext_capability(5381)"));
}

TEST("sgl target text - a ray query takes the flags its trace hands it through a local as its template")
{
    // EMIT-159: a local given a constant and never assigned again is that constant; a mixed world's trace hands its
    // flags on through one
    constexpr auto source = "require ray_query\n"
                            "\n"
                            "binding work:\n"
                            "    world: acceleration_structure[.mixed]\n"
                            "    values: mut buffer[float]\n"
                            "\n"
                            "struct ball:\n"
                            "    normal: vec3\n"
                            "\n"
                            "fun nothing(b: procedural_box) -> report[ball] => report.none()\n"
                            "\n"
                            "@compute(64) fun main_cs(@thread_id id: int3){work}:\n"
                            "    let r = ray(origin = pos3(0.0, 0.0, 0.0), direction = vec3(0.0, 0.0, 1.0))\n"
                            "    work.values[id.x] = work.world.trace(r, nothing, flags = "
                            "ray_flags.accept_first_hit_and_end_search).t\n";
    auto const out = compiled(source, target::hlsl_dx12);
    REQUIRE(out.has_value());
    CHECK(out.value().text.contains("RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH>"));
    // EMIT-184: known flags that force nothing leave a vulkan query without the micromap flag and its capability
    auto device = sgl::check::feature_set();
    device.set(sgl::check::feature::opacity_micromap);
    auto const vulkan = compiled(source, target::hlsl_vulkan, device);
    REQUIRE(vulkan.has_value());
    CHECK(!vulkan.value().text.contains("OPACITY_MICROMAPS"));
    CHECK(!vulkan.value().text.contains("ext_capability(5381)"));
}

TEST("sgl target text - an HLSL entry point whose path ends in a discard still ends in a return (EMIT-117)")
{
    // HLSL's discard goes on as a helper, so DXC asks a return of the path that discards, at the function's end
    constexpr auto source = "struct varyings:\n"
                            "    @position position: hpos4\n"
                            "\n"
                            "@pixel struct target:\n"
                            "    color: float4\n"
                            "\n"
                            "@pixel fun every_other_ps(p: varyings) -> target:\n"
                            "    let column = p.position.x as int\n"
                            "    if column % 2 == 1:\n"
                            "        discard\n"
                            "    else:\n"
                            "        return {color = float4(1.0, 1.0, 1.0, 1.0)}\n"
                            "\n"
                            "@pixel fun plain_ps(p: varyings) -> target:\n"
                            "    return {color = float4(1.0, 1.0, 1.0, 1.0)}\n";
    for (auto const t : {target::hlsl_dx12, target::hlsl_vulkan})
    {
        auto const e = sgl::compile_to_text({.source = source, .entry_point = "every_other_ps", .target = t});
        REQUIRE(e.has_value());
        CHECK(e.value().text.contains("        discard;\n"));
        CHECK(e.value().text.ends_with("    return (target)0;\n}\n")).dump("text", e.value().text);
        // an entry that discards nowhere is written as before
        auto const plain = sgl::compile_to_text({.source = source, .entry_point = "plain_ps", .target = t});
        REQUIRE(plain.has_value());
        CHECK(!plain.value().text.contains("(target)0"));
    }
}

TEST("sgl target text - HLSL for dx12 writes an if whose one statement is a discard as clip, and no other text does "
     "(EMIT-296)")
{
    constexpr auto source = "struct varyings:\n"
                            "    @position position: hpos4\n"
                            "    uv: float2\n"
                            "\n"
                            "@pixel fun cut_ps(p: varyings) -> float4:\n"
                            "    if p.uv.x < 0.5 or p.uv.y > 0.25 => discard\n"
                            "    return float4(p.uv.x, p.uv.y, 0.0, 1.0)\n"
                            "\n"
                            "binding look:\n"
                            "    on: int\n"
                            "\n"
                            "@pixel fun sloped_ps(p: varyings){look} -> float4:\n"
                            "    if look.on > 0 or ddx(p.uv.x) > 0.25 => discard\n"
                            "    return float4(p.uv.x, p.uv.y, 0.0, 1.0)\n"
                            "\n"
                            "@pixel fun chained_ps(p: varyings) -> float4:\n"
                            "    let mut o = float4(1.0)\n"
                            "    if p.uv.x < 0.25:\n"
                            "        o = float4(0.5)\n"
                            "    else if p.uv.y < 0.5:\n"
                            "        discard\n"
                            "    return o\n"
                            "\n"
                            "@pixel fun kept_ps(p: varyings) -> float4:\n"
                            "    let mut o = float4(1.0)\n"
                            "    if p.uv.x < 0.5:\n"
                            "        discard\n"
                            "    else:\n"
                            "        o = float4(0.5)\n"
                            "    return o\n";
    auto const text_of = [&](cc::string_view entry, target t)
    {
        auto const e = sgl::compile_to_text({.source = source, .entry_point = entry, .target = t});
        CHECK(e.has_value()).dump("entry", entry).dump("error", e.has_error() ? e.error() : cc::string());
        return e.has_value() ? e.value().text : cc::string();
    };
    // a pure right operand is `or()` (EMIT-297)
    auto const cut = text_of("cut_ps", target::hlsl_dx12);
    CHECK(cut.contains("    clip(or(p.uv.x < 0.5, p.uv.y > 0.25) ? -1.0 : 1.0);\n")).dump("text", cut);
    CHECK(!cut.contains("discard;")).dump("text", cut);
    // a derivative keeps `||` (EMIT-297), and the condition stands whole ahead of `?`, which binds looser than `||`
    auto const sloped = text_of("sloped_ps", target::hlsl_dx12);
    CHECK(sloped.contains("    clip(look.on > 0 || ddx_coarse(p.uv.x) > 0.25 ? -1.0 : 1.0);\n")).dump("text", sloped);
    CHECK(!sloped.contains("discard;")).dump("text", sloped);
    // an `else if` that only discards is the `else`'s one statement
    auto const chained = text_of("chained_ps", target::hlsl_dx12);
    CHECK(chained.contains("    else\n    {\n        clip(p.uv.y < 0.5 ? -1.0 : 1.0);\n    }\n")).dump("text", chained);
    // an `if` with an `else` stays one
    auto const kept = text_of("kept_ps", target::hlsl_dx12);
    CHECK(kept.contains("        discard;\n")).dump("text", kept);
    CHECK(!kept.contains("clip(")).dump("text", kept);
    for (auto const t : {target::hlsl_vulkan, target::wgsl, target::msl})
        for (auto const entry : {"cut_ps", "chained_ps"})
        {
            auto const other = text_of(entry, t);
            CHECK(!other.contains("clip(")).dump("entry", entry).dump("text", other);
            CHECK((other.contains("discard;") || other.contains("discard_fragment();"))).dump("text", other);
        }
}

TEST("sgl target text - a local named clip does not hide the clip a discard is written as")
{
    constexpr auto source = "struct varyings:\n"
                            "    @position position: hpos4\n"
                            "    uv: float2\n"
                            "\n"
                            "@pixel fun cut_ps(p: varyings) -> float4:\n"
                            "    let clip = p.uv.x * 2.0\n"
                            "    if clip < 0.5 => discard\n"
                            "    return float4(clip, p.uv.y, 0.0, 1.0)\n";
    auto const e = sgl::compile_to_text({.source = source, .entry_point = "cut_ps", .target = target::hlsl_dx12});
    REQUIRE(e.has_value());
    auto const& text = e.value().text;
    CHECK(text.contains("    clip(clip_ < 0.5 ? -1.0 : 1.0);\n")).dump("text", text);
}

TEST("sgl target text - HLSL for dx12 keeps an if that only discards a branch where costly work may follow it "
     "(EMIT-296)")
{
    constexpr auto source = "struct varyings:\n"
                            "    @position position: hpos4\n"
                            "    uv: float2\n"
                            "\n"
                            "binding pass:\n"
                            "    cutoff: float\n"
                            "    layers: int\n"
                            "    weights: buffer[float]\n"
                            "    albedo: texture_2d[float4]\n"
                            "    sampler linear:\n"
                            "        filter = .linear\n"
                            "\n"
                            "fun brighten(x: float) -> float:\n"
                            "    const if target_language == .hlsl:\n"
                            "        \"hlsl\n"
                            "            $result = $x * 2.0;\n"
                            "        \"\n"
                            "    else:\n"
                            "        return x * 2.0\n"
                            "\n"
                            "@pixel fun sampled_ps(p: varyings){pass} -> float4:\n"
                            "    if p.uv.x < pass.cutoff => discard\n"
                            "    return pass.albedo.sample(p.uv, pass.linear)\n"
                            "\n"
                            "@pixel fun weighted_ps(p: varyings){pass} -> float4:\n"
                            "    if p.uv.x < pass.cutoff => discard\n"
                            "    return float4(pass.weights[1])\n"
                            "\n"
                            "@pixel fun looped_ps(p: varyings){pass} -> float4:\n"
                            "    if p.uv.x < pass.cutoff => discard\n"
                            "    let mut total = 0.0\n"
                            "    for i in 0 ..< pass.layers:\n"
                            "        total += p.uv.y\n"
                            "    return float4(total)\n"
                            "\n"
                            "@pixel fun in_loop_ps(p: varyings){pass} -> float4:\n"
                            "    for i in 0 ..< pass.layers:\n"
                            "        if p.uv.x < (i as float) * pass.cutoff => discard\n"
                            "    return float4(1.0)\n"
                            "\n"
                            "@pixel fun texted_ps(p: varyings){pass} -> float4:\n"
                            "    if p.uv.x < pass.cutoff => discard\n"
                            "    return float4(brighten(p.uv.y))\n"
                            "\n"
                            "@pixel fun plain_ps(p: varyings){pass} -> float4:\n"
                            "    if p.uv.x < pass.cutoff => discard\n"
                            "    return float4(p.uv.y * pass.cutoff, ddx(p.uv.x), 0.0, 1.0)\n"
                            "\n"
                            "@pixel fun returned_ps(p: varyings){pass} -> float4:\n"
                            "    if p.uv.y > 0.5:\n"
                            "        if p.uv.x < pass.cutoff => discard\n"
                            "        return float4(0.0)\n"
                            "    return pass.albedo.sample(p.uv, pass.linear, level = 0.0)\n"
                            "\n"
                            "@pixel fun lost_then_sampled_ps(p: varyings){pass} -> float4:\n"
                            "    if p.uv.x < pass.cutoff => discard\n"
                            "    if p.uv.y > 0.5:\n"
                            "        discard\n"
                            "        return pass.albedo.sample(p.uv, pass.linear, level = 0.0)\n"
                            "    return float4(0.0)\n"
                            "\n"
                            "@pixel fun stored_index_ps(p: varyings){pass} -> float4:\n"
                            "    if p.uv.x < pass.cutoff => discard\n"
                            "    @indexed(.memory) let mut values = [p.uv.x, p.uv.y]\n"
                            "    values[(pass.weights[0] as int) & 1] = 1.0\n"
                            "    return float4(values[0], values[1], 0.0, 1.0)\n"
                            "\n"
                            "@pixel fun once_ps(p: varyings){pass} -> float4:\n"
                            "    loop:\n"
                            "        if p.uv.x < pass.cutoff => discard\n"
                            "        break\n"
                            "    return float4(1.0)\n";
    struct expected
    {
        cc::string_view entry;
        bool is_flat = false;
    };
    // a sample, a buffer's element, a loop after it or around it, and a body in the target's own text are costly; a
    // constant, a derivative, arithmetic and the result are not, nor what only a path past a `return` reaches
    // a path goes on past another discard, a store's index is read, and a loop whose body ends in a `break` is none
    constexpr expected k_entries[] = {
        {"sampled_ps"},      {"weighted_ps"},    {"looped_ps"},         {"in_loop_ps"},
        {"texted_ps"},       {"plain_ps", true}, {"returned_ps", true}, {"lost_then_sampled_ps"},
        {"stored_index_ps"}, {"once_ps", true},
    };
    for (auto const& e : k_entries)
    {
        auto const emitted
            = sgl::compile_to_text({.source = source, .entry_point = e.entry, .target = target::hlsl_dx12});
        REQUIRE(emitted.has_value()).dump("entry", e.entry).dump("error", emitted.has_error() ? emitted.error() : "");
        auto const& text = emitted.value().text;
        CHECK(text.contains("clip(") == e.is_flat).dump("entry", e.entry).dump("text", text);
        CHECK(text.contains("discard;") == !e.is_flat).dump("entry", e.entry).dump("text", text);
    }
}
