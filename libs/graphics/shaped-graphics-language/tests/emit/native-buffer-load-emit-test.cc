#include "emit-test-support.hh"
#include "native-debug-support.hh"

#include <babel-data/shader/dxil_container.hh>
#include <babel-data/shader/llvm37.hh>
#include <babel-data/shader/llvm_bitstream.hh>
#include <clean-core/algorithm/sort.hh>
#include <clean-core/platform/file_path.hh>
#include <clean-core/streams/file_stream.hh>
#include <clean-core/string/format.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>

#include <cstdlib>
#include <filesystem>

using namespace cc::primitive_defines;
using sgl::check::feature;
using sgl::emit::target;

// What SGL's own DXIL states of the buffers it reads, read back from the module: each handle's `ResourceProperties`
// and each `rawBufferLoad`'s offset and mask, compared with what DXC writes for the same HLSL.

namespace
{
/// What a module's `annotateHandle` and `rawBufferLoad` calls state, in the order the module holds them.
struct buffer_calls
{
    /// The first word of each handle's `ResourceProperties`: its kind, base alignment and flags.
    cc::vector<i64> properties;
    struct load
    {
        /// A structured buffer's offset into its element, a raw buffer's constant byte address; -1 for another value.
        i64 offset = -1;
        i64 mask = 0;
    };
    cc::vector<load> loads;
    /// The `getDimensions` calls, which read a buffer's length.
    isize dimensions = 0;
};

[[nodiscard]] buffer_calls calls_of(cc::span<byte const> bytes)
{
    auto calls = buffer_calls();
    auto const c = babel::dxil::read(bytes);
    REQUIRE(c.has_value());
    auto const* const part = c.value().part_named("DXIL");
    REQUIRE(part != nullptr);
    auto const p = babel::dxil::program_of(*part);
    REQUIRE(p.has_value());
    auto const bc = babel::llvm::read_bitstream(p.value().bitcode);
    REQUIRE(bc.has_value());
    auto const read = babel::llvm37::read(bc.value());
    REQUIRE(read.has_value());
    auto const& m = read.value();
    auto const integer = [&](babel::llvm37::value const& v)
    {
        auto out = i64(-1);
        if (v.kind != babel::llvm37::value_kind::constant || !m.integer_of(v.index, out))
            return i64(-1);
        return out;
    };
    for (auto const& b : m.bodies)
        for (auto const& i : b.instructions)
        {
            if (i.code != babel::llvm37::inst_code::call)
                continue;
            auto const name = m.callee_name(b, i);
            auto const operands = m.operands_of(b, i);
            if (name == "dx.op.annotateHandle")
            {
                // the properties are a constant structure of two words
                auto const props = m.value_of(b, operands[3]);
                REQUIRE(props.kind == babel::llvm37::value_kind::constant);
                auto const& aggregate = m.constants[props.index];
                REQUIRE(aggregate.count == 2);
                calls.properties.push_back(integer(m.values[m.constant_operands[aggregate.first]]));
            }
            else if (name == "dx.op.getDimensions")
                ++calls.dimensions;
            else if (name.starts_with("dx.op.rawBufferLoad."))
            {
                auto const offset = integer(m.value_of(b, operands[4]));
                calls.loads.push_back({.offset = offset >= 0 ? offset : integer(m.value_of(b, operands[3])),
                                       .mask = integer(m.value_of(b, operands[5]))});
            }
        }
    return calls;
}

[[nodiscard]] buffer_calls native_calls_of(cc::string_view source,
                                           cc::string_view entry,
                                           sgl::check::feature_set features
                                           = sgl::check::feature_set(feature::shader_f16, feature::shader_int64),
                                           sgl::check::undefined_guard guard = sgl::check::undefined_guard::none)
{
    auto const e = sgl::compile_to_text({.source = source,
                                         .entry_point = entry,
                                         .target = target::hlsl_dx12,
                                         .guards_undefined = guard,
                                         .device_features = features,
                                         .native = sgl::emit::native_route::require});
    REQUIRE(e.has_value()).dump("error", e.has_error() ? e.error() : cc::string());
    REQUIRE(!e.value().dxil.empty());
    return calls_of(e.value().dxil);
}
} // namespace

TEST("sgl native dxil - a structured buffer states its base alignment as DXC does: a structure's or a matrix's widest "
     "scalar, and none of a scalar or a vector")
{
    // `ResourceProperties`' first word: the kind in bits 0 to 7, the alignment's log2 in 8 to 11, a UAV in bit 12
    constexpr auto source = R"(require shader_f16
require shader_int64
struct words:
    a: float
    b: uint
struct halves:
    a: half
    b: half
struct longs:
    a: ulong
    b: float
binding pass:
    scalars: buffer[float]
    vectors: buffer[float4]
    structures: buffer[words]
    narrow: buffer[halves]
    wide: buffer[longs]
    matrices: buffer[mat4]
    written: mut buffer[words]
    raw: bytes
@compute(64) fun cs(@thread_id id: int3){pass}:
    let i = id.x
    let w = pass.wide[i]
    let total = pass.scalars[i] + pass.vectors[i].x + pass.structures[i].a + (pass.narrow[i].a as float)
        + float(w.a as uint) + w.b + (pass.matrices[i] * float4(1.0)).y + float(pass.raw.load((i as uint) * 4u))
    pass.written[i] = words(a = total, b = 1u)
)";
    auto calls = native_calls_of(source, "cs");
    // DXC 1.9.2602's for the HLSL twin, in the order of the binding: 12, 12, 524, 268, 780, 524, 4620 and 11; the module
    // makes its handles in an order of its own, so both lists are compared sorted
    auto expected
        = cc::vector<i64>{12, 12, 2 << 8 | 12, 1 << 8 | 12, 3 << 8 | 12, 2 << 8 | 12, 1 << 12 | 2 << 8 | 12, 11};
    cc::sort(expected);
    cc::sort(calls.properties);
    REQUIRE(calls.properties.size() == expected.size());
    for (auto k = isize(0); k < calls.properties.size(); ++k)
        CHECK(calls.properties[k] == expected[k]).dump("handle", k);
}

TEST("sgl native dxil - each element of a binding array of structured buffers states its base alignment")
{
    constexpr auto source = R"(require binding_arrays
struct words:
    a: float
    b: uint
binding pass:
    many: buffer[words][3]
    sink: mut buffer[float]
@compute(64) fun cs(@thread_id id: int3){pass}:
    pass.sink[id.x] = pass.many[nonuniform (id.x % 3)][id.x].a + pass.many[1][id.x].a
)";
    auto const calls = native_calls_of(source, "cs", sgl::check::feature_set(feature::binding_arrays));
    // every handle of `many`, made per index, is a structure of 32-bit words; `sink` a UAV of floats
    auto structures = 0;
    for (auto const p : calls.properties)
        if (p != (1 << 12 | 12))
        {
            CHECK(p == (2 << 8 | 12)).dump("properties", p);
            ++structures;
        }
    CHECK(structures >= 2);
}

TEST("sgl native dxil - a library's handle states its structured buffer's base alignment")
{
    constexpr auto source = R"(require shader_f16
require raytracing_pipeline
struct radiance:
    color: float
rays rs:
    primary: radiance
struct halves:
    a: half
    b: half
binding frame:
    items: buffer[halves]
    output: mut buffer[float]
@raygen fun start(@launch_id id: int3){frame}:
    frame.output[id.x] = float(frame.items[id.x].b)
@miss fun sky(p: mut radiance):
    p.color = 1.0
@raytracing pipeline path:
    rays = rs
    raygen = start
    miss.primary = sky
)";
    auto calls
        = native_calls_of(source, "start", sgl::check::feature_set(feature::shader_f16, feature::raytracing_pipeline));
    cc::sort(calls.properties);
    auto const expected = cc::vector<i64>{1 << 8 | 12, 1 << 12 | 12};
    REQUIRE(calls.properties.size() == expected.size());
    for (auto k = isize(0); k < expected.size(); ++k)
        CHECK(calls.properties[k] == expected[k]).dump("handle", k);
}

// EMIT-298: a read of a buffer reads only the parts of its value the program reads, as DXC's compile of the HLSL does.

namespace
{
constexpr auto k_parts = R"(struct rec:
    a: float4
    b: float
    c: float
    d: float
    e: float
struct inner:
    p: float3
    q: float
struct outer:
    m: float4
    n: inner
    w: float[3]
    k: uint2
binding pass:
    vectors: buffer[float4]
    items: buffer[rec]
    outers: buffer[outer]
    sink: mut buffer[float]
    sink4: mut buffer[float4]
    inners: mut buffer[inner]
@compute(64) fun one(@thread_id id: int3){pass}:
    pass.sink[id.x] = pass.vectors[id.x].y
@compute(64) fun two(@thread_id id: int3){pass}:
    let v = pass.vectors[id.x]
    pass.sink[id.x] = v.x + v.y
@compute(64) fun three(@thread_id id: int3){pass}:
    let v = pass.vectors[id.x]
    pass.sink[id.x] = v.x + v.y + v.z
@compute(64) fun four(@thread_id id: int3){pass}:
    let v = pass.vectors[id.x]
    pass.sink[id.x] = v.x + v.y + v.z + v.w
@compute(64) fun apart(@thread_id id: int3){pass}:
    let v = pass.vectors[id.x]
    pass.sink[id.x] = v.x + v.w
@compute(64) fun swizzled(@thread_id id: int3){pass}:
    let s = pass.vectors[id.x].zy
    pass.sink[id.x] = s.x * s.y
@compute(64) fun swizzled_whole(@thread_id id: int3){pass}:
    pass.sink4[id.x] = pass.vectors[id.x].wzyx
@compute(64) fun on_one_branch(@thread_id id: int3){pass}:
    let v = pass.vectors[id.x]
    let mut x = 0.0
    if id.x > 3:
        x = v.w
    pass.sink[id.x] = x
@compute(64) fun on_each_branch(@thread_id id: int3){pass}:
    let v = pass.vectors[id.x]
    let mut x = 0.0
    if id.x > 3:
        x = v.y
    else:
        x = v.x * 2.0
    pass.sink[id.x] = x
@compute(64) fun whole(@thread_id id: int3){pass}:
    pass.sink4[id.x] = pass.vectors[id.x] * 2.0
@compute(64) fun members(@thread_id id: int3){pass}:
    let r = pass.items[id.x]
    pass.sink[id.x] = r.a.w + r.d
@compute(64) fun nested(@thread_id id: int3){pass}:
    let o = pass.outers[id.x]
    pass.inners[id.x] = o.n
    pass.sink[id.x] = o.w[1] + float(o.k.y)
)";

/// A load as `calls_of` reads it: its offset and its mask.
struct expected_load
{
    i64 offset = 0;
    i64 mask = 0;
};

struct parts_case
{
    cc::string_view entry;
    cc::vector<expected_load> loads;
};

[[nodiscard]] cc::vector<parts_case> parts_cases()
{
    return {
        {"one", {{4, 1}}},
        {"two", {{0, 3}}},
        {"three", {{0, 7}}},
        {"four", {{0, 15}}},
        {"apart", {{0, 1}, {12, 1}}},
        {"swizzled", {{4, 3}}},
        {"swizzled_whole", {{0, 15}}},
        {"on_one_branch", {{12, 1}}},
        {"on_each_branch", {{0, 3}}},
        {"whole", {{0, 15}}},
        {"members", {{12, 1}, {24, 1}}},
        // a struct read whole, copied into its value's layout, an array's element and a vector's lane
        {"nested", {{16, 15}, {36, 1}, {52, 1}}},
    };
}

void check_loads(buffer_calls const& calls, parts_case const& c, cc::string_view guard)
{
    REQUIRE(calls.loads.size() == c.loads.size()).dump("entry", c.entry).dump("guard", guard);
    for (auto k = isize(0); k < c.loads.size(); ++k)
    {
        CHECK(calls.loads[k].offset == c.loads[k].offset).dump("entry", c.entry).dump("guard", guard).dump("load", k);
        CHECK(calls.loads[k].mask == c.loads[k].mask).dump("entry", c.entry).dump("guard", guard).dump("load", k);
    }
}

/// The SPIR-V of `entry`, where SGL writes it itself.
[[nodiscard]] cc::vector<u32> native_spirv_of(cc::string_view source, cc::string_view entry)
{
    auto const e = sgl::compile_to_text({.source = source,
                                         .entry_point = entry,
                                         .target = target::hlsl_vulkan,
                                         .native = sgl::emit::native_route::require});
    REQUIRE(e.has_value()).dump("error", e.has_error() ? e.error() : cc::string());
    REQUIRE(!e.value().spirv.empty());
    return cc::move(e.value().spirv);
}

/// How many `OpLoad`s of `module` give a value of four lanes.
[[nodiscard]] isize four_lane_loads_of(cc::span<u32 const> words)
{
    auto fours = cc::vector<u32>();
    auto count = isize(0);
    for (auto at = isize(5); at < words.size(); at += isize(words[at] >> 16))
    {
        auto const opcode = words[at] & 0xffffu;
        if (opcode == 23 && words[at + 3] == 4) // OpTypeVector of four
            fours.push_back(words[at + 1]);
        if (opcode == 61) // OpLoad
            for (auto const t : fours)
                count += words[at + 1] == t ? 1 : 0;
    }
    return count;
}
} // namespace

TEST("sgl native dxil - a buffer load's mask holds the lanes the program reads, its offset past those it does not")
{
    for (auto const& c : parts_cases())
        check_loads(native_calls_of(k_parts, c.entry), c, "none");
}

TEST("sgl native dxil - each robustness profile still guards a narrowed load by the buffer's length")
{
    // LEGAL-66: the guard tests the element's index, which every part's address reads, so the narrower load stays in
    // the element the test passed
    for (auto const guard :
         {sgl::check::undefined_guard::abort, sgl::check::undefined_guard::report, sgl::check::undefined_guard::define})
        for (auto const& c : parts_cases())
        {
            auto const calls = native_calls_of(k_parts, c.entry, {}, guard);
            CHECK(calls.dimensions > 0).dump("entry", c.entry).dump("guard", int(guard));
            check_loads(calls, c, cc::format("{}", int(guard)));
        }
}

TEST("sgl native spirv - a buffer load reads only the member or the lone lane the program reads, which spirv-val takes")
{
    struct spirv_case
    {
        cc::string_view entry;
        isize four_lane_loads;
    };
    // a lane read alone is a scalar load, and a vector of more than one lane read is loaded whole, since SPIR-V has no
    // pointer to a run of lanes
    constexpr spirv_case cases[] = {
        {"one", 0},
        {"two", 1},
        {"three", 1},
        {"four", 1},
        {"apart", 1},
        {"swizzled", 1},
        {"swizzled_whole", 1},
        {"on_one_branch", 0},
        {"on_each_branch", 1},
        {"whole", 1},
        {"members", 0},
        {"nested", 0},
    };
    auto dir = cc::temp_file_path("sgl-load-parts");
    auto ec = std::error_code();
    std::filesystem::create_directories(dir.c_str_materialize(), ec);
    for (auto const& c : cases)
    {
        auto const words = native_spirv_of(k_parts, c.entry);
        CHECK(four_lane_loads_of(words) == c.four_lane_loads).dump("entry", c.entry);
        auto const path = cc::format("{}/{}.spv", dir, c.entry);
        auto adapter = cc::file_write_stream_adapter::create(path);
        REQUIRE(adapter.has_value());
        auto stream = adapter.value().stream();
        REQUIRE(stream.write(cc::span<u32 const>(words).as_bytes()).has_value());
        REQUIRE(stream.flush().has_value());
    }
#if defined(CC_OS_EMSCRIPTEN) || defined(CC_OS_IOS) || defined(CC_OS_TVOS)
    std::filesystem::remove_all(dir.c_str_materialize(), ec);
    SKIP("this platform runs no spirv-val, and has no std::system to start one with");
#else
#if defined(CC_OS_WINDOWS)
    auto const has_validator = std::system("spirv-val --version > NUL 2>&1") == 0;
#else
    auto const has_validator = std::system("spirv-val --version > /dev/null 2>&1") == 0;
#endif
    auto const valid
        = !has_validator
       || std::system(cc::format("spirv-val --target-env vulkan1.3 --scalar-block-layout \"{}\"", dir).c_str_materialize())
              == 0;
    std::filesystem::remove_all(dir.c_str_materialize(), ec);
    if (!has_validator)
        SKIP("no spirv-val on the path");
    CHECK(valid);
#endif
}

TEST("sgl native - a load a debugger's variable names narrows as without debug info, its variable stated by the parts "
     "loaded (EMIT-267, EMIT-298)")
{
    // `full` names each `let` by the loaded value itself, which narrows as it does at `none`: no instruction changes,
    // and each debug value states the parts loaded, the parts not loaded optimized out
    auto const compiled = [&](cc::string_view entry, target t, sgl::emit::debug_info level)
    {
        auto e = sgl::compile_to_text({.source = k_parts,
                                       .source_name = "parts.sgl",
                                       .entry_point = entry,
                                       .target = t,
                                       .native = sgl::emit::native_route::require,
                                       .native_debug_info = level});
        REQUIRE(e.has_value()).dump("entry", entry).dump("error", e.has_error() ? e.error() : cc::string());
        return cc::move(e.value());
    };
    auto dir = cc::temp_file_path("sgl-load-parts-full");
    auto ec = std::error_code();
    std::filesystem::create_directories(dir.c_str_materialize(), ec);
    for (auto const& c : parts_cases())
    {
        auto const dx_none = compiled(c.entry, target::hlsl_dx12, sgl::emit::debug_info::none);
        auto const dx_full = compiled(c.entry, target::hlsl_dx12, sgl::emit::debug_info::full);
        CHECK(sgl_test::native::same<byte>(sgl_test::native::part_of(dx_full.dxil, "DXIL"),
                                           sgl_test::native::part_of(dx_none.dxil, "DXIL")))
            .dump("entry", c.entry);
        check_loads(calls_of(dx_full.dxil), c, "full");

        auto const vk_none = compiled(c.entry, target::hlsl_vulkan, sgl::emit::debug_info::none);
        auto const vk_full = compiled(c.entry, target::hlsl_vulkan, sgl::emit::debug_info::full);
        CHECK(sgl_test::native::same<u32>(sgl_test::native::without_lines(vk_full.spirv),
                                          sgl_test::native::without_lines(vk_none.spirv)))
            .dump("entry", c.entry);
        auto const path = cc::format("{}/{}.spv", dir, c.entry);
        auto adapter = cc::file_write_stream_adapter::create(path);
        REQUIRE(adapter.has_value());
        auto stream = adapter.value().stream();
        REQUIRE(stream.write(cc::span<u32 const>(vk_full.spirv).as_bytes()).has_value());
        REQUIRE(stream.flush().has_value());
    }

    // `r.a.w` and `r.d` are read alone, so SPIR-V loads each lane by itself: `r` is stated by those two parts, each
    // indexed down to it, and never whole
    // the names are views into the module, which must outlive them
    auto const members_module = compiled("members", target::hlsl_vulkan, sgl::emit::debug_info::full);
    auto const members = sgl_test::native::debug_variables_of(members_module.spirv);
    auto const* const r = members.named("r");
    REQUIRE(r != nullptr);
    auto stated = cc::vector<u32>();
    for (auto const& s : members.statements)
        if (s.variable == r->id)
            stated.push_back(s.indexes);
    cc::sort(stated);
    REQUIRE(stated.size() == 2);
    CHECK(stated[0] == 1u); // `d`: its member
    CHECK(stated[1] == 2u); // `a.w`: its member, then its lane

#if defined(CC_OS_EMSCRIPTEN) || defined(CC_OS_IOS) || defined(CC_OS_TVOS)
    std::filesystem::remove_all(dir.c_str_materialize(), ec);
    SKIP("this platform runs no spirv-val, and has no std::system to start one with");
#else
#if defined(CC_OS_WINDOWS)
    auto const has_validator = std::system("spirv-val --version > NUL 2>&1") == 0;
#else
    auto const has_validator = std::system("spirv-val --version > /dev/null 2>&1") == 0;
#endif
    auto const valid
        = !has_validator
       || std::system(cc::format("spirv-val --target-env vulkan1.3 --scalar-block-layout \"{}\"", dir).c_str_materialize())
              == 0;
    std::filesystem::remove_all(dir.c_str_materialize(), ec);
    if (!has_validator)
        SKIP("no spirv-val on the path");
    CHECK(valid);
#endif
}

namespace
{
// EMIT-267 beside EMIT-298: what the variables of a narrowed load are stated by, at which of their leaves
constexpr auto k_described_parts = R"(struct inner:
    p: float3
    q: float
struct outer:
    m: float4
    n: inner
    w: float[3]
    k: uint2
struct placed:
    a: float
    t: mat3
    f: affine3
binding pass:
    outers: buffer[outer]
    matrices: buffer[mat4]
    placements: buffer[placed]
    sink: mut buffer[float]
    inners: mut buffer[inner]
@compute(64) fun copied(@thread_id id: int3){pass}:
    let o = pass.outers[id.x]
    pass.inners[id.x] = o.n
    pass.sink[id.x] = o.w[1] + float(o.k.y)
@compute(64) fun again(@thread_id id: int3){pass}:
    let o = pass.outers[id.x]
    let w = o.w
    pass.sink[id.x] = w[1]
@compute(64) fun matrix(@thread_id id: int3){pass}:
    let m = pass.matrices[id.x]
    pass.sink[id.x] = m.column(2).z
@compute(64) fun matrices_in_struct(@thread_id id: int3){pass}:
    let s = pass.placements[id.x]
    pass.sink[id.x] = s.t.column(2).y + s.f.row(1).w
@compute(64) fun on_branches(@thread_id id: int3){pass}:
    let o = pass.outers[id.x]
    let mut x = 0.0
    if id.x > 3:
        let v = o.m
        x = v.y
    else:
        x = o.w[2]
    pass.sink[id.x] = x
)";

/// The leaves the program `text` states variable `name` at, each `debug_value` once, in the order they stand.
[[nodiscard]] cc::vector<u32> stated_leaves_of(cc::string_view text, cc::string_view name)
{
    auto leaves = cc::vector<u32>();
    auto const marker = cc::format(":{} ", name);
    for (auto at = text.find("debug_value v"); at >= 0; at = text.find("debug_value v", at + 1))
    {
        auto const end = text.find(cc::string_view("\n"), at);
        auto const line = text.subview({.offset = at, .size = (end >= 0 ? end : text.size()) - at});
        // a part stated optimized out, `debug_value v1:o ? 4 undefined f32`, states no value
        if (line.find(cc::string_view(marker)) < 0 || line.find(cc::string_view(" undefined ")) >= 0)
            continue;
        // `debug_value v1:o %5 4`: the leaf is the last word
        auto leaf = u32(0);
        auto k = line.size();
        while (k > 0 && line[k - 1] >= '0' && line[k - 1] <= '9')
            --k;
        for (; k < line.size(); ++k)
            leaf = leaf * 10 + u32(line[k] - '0');
        leaves.push_back(leaf);
    }
    return leaves;
}
} // namespace

TEST("sgl native - a narrowed load states its variables at their leaves: through a copy into another layout, a load "
     "narrowed again, a matrix's column and a branch (EMIT-267, EMIT-298)")
{
    struct described
    {
        cc::string_view entry;
        cc::string_view variable;
        cc::vector<u32> leaves;
    };
    // `outer`'s leaves: m 0 to 3, n.p 4 to 6, n.q 7, w 8 to 10, k 11 and 12; `placed`'s: a 0, t 1 to 9 a column at a
    // time, f 10 to 21 a row at a time
    auto const cases = cc::vector<described>{
        // `o` names the copy of the load into its value's layout; `n` loaded whole is stated from its first leaf
        {"copied", "o", {4, 9, 12}},
        // `w` is read whole first, so its load narrows again in the next round
        {"again", "o", {9}},
        {"again", "w", {1}},
        {"matrix", "m", {10}},
        {"matrices_in_struct", "s", {8, 17}},
        {"on_branches", "o", {1, 10}},
        {"on_branches", "v", {1}},
    };
    auto dir = cc::temp_file_path("sgl-load-parts-described");
    auto ec = std::error_code();
    std::filesystem::create_directories(dir.c_str_materialize(), ec);
    for (auto const& c : cases)
    {
        for (auto const t : {target::hlsl_dx12, target::hlsl_vulkan})
        {
            auto const request = [&](sgl::emit::debug_info level)
            {
                return sgl::compile_to_text({.source = k_described_parts,
                                             .source_name = "described.sgl",
                                             .entry_point = c.entry,
                                             .target = t,
                                             .native = sgl::emit::native_route::require,
                                             .native_debug_info = level});
            };
            auto const none = request(sgl::emit::debug_info::none);
            auto const full = request(sgl::emit::debug_info::full);
            REQUIRE(none.has_value()).dump("entry", c.entry).dump("error", none.has_error() ? none.error() : cc::string());
            REQUIRE(full.has_value()).dump("entry", c.entry).dump("error", full.has_error() ? full.error() : cc::string());
            auto leaves = stated_leaves_of(full.value().text, c.variable);
            cc::sort(leaves);
            CHECK(leaves.size() == c.leaves.size())
                .dump("entry", c.entry)
                .dump("variable", c.variable)
                .dump("program", full.value().text);
            for (auto k = isize(0); k < leaves.size() && k < c.leaves.size(); ++k)
                CHECK(leaves[k] == c.leaves[k]).dump("entry", c.entry).dump("variable", c.variable).dump("leaf", k);
            if (t == target::hlsl_dx12)
                CHECK(sgl_test::native::same<byte>(sgl_test::native::part_of(full.value().dxil, "DXIL"),
                                                   sgl_test::native::part_of(none.value().dxil, "DXIL")))
                    .dump("entry", c.entry);
            else
            {
                CHECK(sgl_test::native::same<u32>(sgl_test::native::without_lines(full.value().spirv),
                                                  sgl_test::native::without_lines(none.value().spirv)))
                    .dump("entry", c.entry);
                auto adapter = cc::file_write_stream_adapter::create(cc::format("{}/{}.spv", dir, c.entry));
                REQUIRE(adapter.has_value());
                auto stream = adapter.value().stream();
                REQUIRE(stream.write(cc::span<u32 const>(full.value().spirv).as_bytes()).has_value());
                REQUIRE(stream.flush().has_value());
            }
        }
    }

#if defined(CC_OS_EMSCRIPTEN) || defined(CC_OS_IOS) || defined(CC_OS_TVOS)
    std::filesystem::remove_all(dir.c_str_materialize(), ec);
    SKIP("this platform runs no spirv-val, and has no std::system to start one with");
#else
#if defined(CC_OS_WINDOWS)
    auto const has_validator = std::system("spirv-val --version > NUL 2>&1") == 0;
#else
    auto const has_validator = std::system("spirv-val --version > /dev/null 2>&1") == 0;
#endif
    auto const valid
        = !has_validator
       || std::system(cc::format("spirv-val --target-env vulkan1.3 --scalar-block-layout \"{}\"", dir).c_str_materialize())
              == 0;
    std::filesystem::remove_all(dir.c_str_materialize(), ec);
    if (!has_validator)
        SKIP("no spirv-val on the path");
    CHECK(valid);
#endif
}

// EMIT-267 at a part optimized out: a variable an earlier description gave a value states the part undefined, so a
// debugger shows no stale value of it, and the code stays that of `none`.

namespace
{
constexpr auto k_restated_parts = R"(struct Four:
    a: float
    b: float
    c: float
    d: float
binding pass:
    items: buffer[Four]
    sink: mut buffer[float]
@compute(64) fun restated(@thread_id id: int3){pass}:
    let mut p = pass.items[id.x + 1]
    pass.sink[id.x] = p.c + p.d
    p = pass.items[id.x]
    pass.sink[id.x + 1] = p.a + p.b
@compute(64) fun once(@thread_id id: int3){pass}:
    let p = pass.items[id.x]
    pass.sink[id.x] = p.a + p.b
@compute(64) fun built(@thread_id id: int3){pass}:
    let mut p = float2(pass.sink[0], pass.sink[1])
    pass.sink[2] = p.x + p.y
    p = float2(pass.sink[3] * 2.0, pass.sink[4])
    pass.sink[5] = p.y
)";

/// The leaves the program `text` states variable `name` optimized out at, `debug_value v1:p ? 2 undefined f32`.
[[nodiscard]] cc::vector<u32> undefined_leaves_of(cc::string_view text, cc::string_view name)
{
    auto leaves = cc::vector<u32>();
    auto const marker = cc::format(":{} ", name);
    for (auto at = text.find("debug_value v"); at >= 0; at = text.find("debug_value v", at + 1))
    {
        auto const end = text.find(cc::string_view("\n"), at);
        auto const line = text.subview({.offset = at, .size = (end >= 0 ? end : text.size()) - at});
        auto const undefined = line.find(cc::string_view(" undefined "));
        if (line.find(cc::string_view(marker)) < 0 || undefined < 0)
            continue;
        auto k = undefined;
        while (k > 0 && line[k - 1] >= '0' && line[k - 1] <= '9')
            --k;
        auto leaf = u32(0);
        for (; k < undefined; ++k)
            leaf = leaf * 10 + u32(line[k] - '0');
        leaves.push_back(leaf);
    }
    return leaves;
}
} // namespace

TEST("sgl native - a part a narrowed load or a dead construct leaves out is stated undefined where an earlier "
     "description gave the variable a value, which changes no instruction and passes spirv-val (EMIT-267, EMIT-298)")
{
    struct described
    {
        cc::string_view entry;
        /// The leaves of `p` stated optimized out: the parts of each load not loaded, the lane of a construct that goes.
        cc::vector<u32> undefined;
    };
    auto const cases = cc::vector<described>{
        // the first load reads `c` and `d`, the second `a` and `b`: each states the others undefined
        {"restated", {0, 1, 2, 3}},
        // one description states the same parts each time it runs, so the parts it leaves out need no record
        {"once", {}},
        // `remove_unused` splits the second `float2`, whose `x` nothing reads
        {"built", {0}},
    };
    auto dir = cc::temp_file_path("sgl-load-parts-undefined");
    auto ec = std::error_code();
    std::filesystem::create_directories(dir.c_str_materialize(), ec);
    for (auto const& c : cases)
    {
        for (auto const t : {target::hlsl_dx12, target::hlsl_vulkan})
        {
            auto const request = [&](sgl::emit::debug_info level)
            {
                return sgl::compile_to_text({.source = k_restated_parts,
                                             .source_name = "restated.sgl",
                                             .entry_point = c.entry,
                                             .target = t,
                                             .native = sgl::emit::native_route::require,
                                             .native_debug_info = level});
            };
            auto const none = request(sgl::emit::debug_info::none);
            auto const full = request(sgl::emit::debug_info::full);
            REQUIRE(none.has_value()).dump("entry", c.entry).dump("error", none.has_error() ? none.error() : cc::string());
            REQUIRE(full.has_value()).dump("entry", c.entry).dump("error", full.has_error() ? full.error() : cc::string());
            auto leaves = undefined_leaves_of(full.value().text, "p");
            cc::sort(leaves);
            CHECK(leaves.size() == c.undefined.size()).dump("entry", c.entry).dump("program", full.value().text);
            for (auto k = isize(0); k < leaves.size() && k < c.undefined.size(); ++k)
                CHECK(leaves[k] == c.undefined[k]).dump("entry", c.entry).dump("leaf", k);
            if (t == target::hlsl_dx12)
            {
                CHECK(sgl_test::native::same<byte>(sgl_test::native::part_of(full.value().dxil, "DXIL"),
                                                   sgl_test::native::part_of(none.value().dxil, "DXIL")))
                    .dump("entry", c.entry);
                continue;
            }
            // each part an `OpUndef` of its type, indexed down to it, past every id the code takes
            CHECK(sgl_test::native::same<u32>(sgl_test::native::without_lines(full.value().spirv),
                                              sgl_test::native::without_lines(none.value().spirv)))
                .dump("entry", c.entry);
            auto indexes = sgl_test::native::undefined_indexes_of(full.value().spirv, "p");
            cc::sort(indexes);
            CHECK(indexes.size() == c.undefined.size()).dump("entry", c.entry);
            for (auto k = isize(0); k < indexes.size() && k < c.undefined.size(); ++k)
                CHECK(indexes[k] == c.undefined[k]).dump("entry", c.entry).dump("index", k);
            auto adapter = cc::file_write_stream_adapter::create(cc::format("{}/{}.spv", dir, c.entry));
            REQUIRE(adapter.has_value());
            auto stream = adapter.value().stream();
            REQUIRE(stream.write(cc::span<u32 const>(full.value().spirv).as_bytes()).has_value());
            REQUIRE(stream.flush().has_value());
        }
    }

#if defined(CC_OS_EMSCRIPTEN) || defined(CC_OS_IOS) || defined(CC_OS_TVOS)
    std::filesystem::remove_all(dir.c_str_materialize(), ec);
    SKIP("this platform runs no spirv-val, and has no std::system to start one with");
#else
#if defined(CC_OS_WINDOWS)
    auto const has_validator = std::system("spirv-val --version > NUL 2>&1") == 0;
#else
    auto const has_validator = std::system("spirv-val --version > /dev/null 2>&1") == 0;
#endif
    auto const valid
        = !has_validator
       || std::system(cc::format("spirv-val --target-env vulkan1.3 --scalar-block-layout \"{}\"", dir).c_str_materialize())
              == 0;
    std::filesystem::remove_all(dir.c_str_materialize(), ec);
    if (!has_validator)
        SKIP("no spirv-val on the path");
    CHECK(valid);
#endif
}

TEST("sgl native - a part stated undefined of a type the code never computes with, or nested in a struct or an array, "
     "changes no instruction and passes spirv-val (EMIT-267, EMIT-298)")
{
    struct described
    {
        cc::string_view name;
        cc::string_view source;
        /// The leaves of `p` stated optimized out, in order.
        cc::vector<u32> undefined;
    };
    // each first load reads one part of `p` and the second another, so each states the parts it leaves out undefined
    auto const cases = cc::vector<described>{
        {"half",
         "require shader_f16\n"
         "struct mixed:\n    a: float\n    h: half\n    d: float\n"
         "binding pass:\n    items: buffer[mixed]\n    sink: mut buffer[float]\n"
         "@compute(64) fun run(@thread_id id: int3){pass}:\n"
         "    let mut p = pass.items[id.x + 1]\n    pass.sink[id.x] = p.d\n"
         "    p = pass.items[id.x]\n    pass.sink[id.x + 1] = p.a\n",
         {0, 1, 1, 2}},
        {"double",
         "require shader_f64\n"
         "struct mixed:\n    a: float\n    w: double\n    d: float\n"
         "binding pass:\n    items: buffer[mixed]\n    sink: mut buffer[float]\n"
         "@compute(64) fun run(@thread_id id: int3){pass}:\n"
         "    let mut p = pass.items[id.x + 1]\n    pass.sink[id.x] = p.d\n"
         "    p = pass.items[id.x]\n    pass.sink[id.x + 1] = p.a\n",
         {0, 1, 1, 2}},
        {"ushort",
         "require shader_int16\n"
         "struct mixed:\n    a: float\n    u: ushort2\n    d: float\n"
         "binding pass:\n    items: buffer[mixed]\n    sink: mut buffer[float]\n"
         "@compute(64) fun run(@thread_id id: int3){pass}:\n"
         "    let mut p = pass.items[id.x + 1]\n    pass.sink[id.x] = p.d\n"
         "    p = pass.items[id.x]\n    pass.sink[id.x + 1] = p.a\n",
         {0, 1, 1, 3}},
        {"nested",
         "struct inner:\n    x: float\n    y: float\n"
         "struct outer:\n    a: float\n    i: inner\n    arr: float[3]\n"
         "binding pass:\n    items: buffer[outer]\n    sink: mut buffer[float]\n"
         "@compute(64) fun run(@thread_id id: int3){pass}:\n"
         "    let mut p = pass.items[id.x + 1]\n    pass.sink[id.x] = p.arr[1]\n"
         "    p = pass.items[id.x]\n    pass.sink[id.x + 1] = p.i.x\n",
         {0, 0, 1, 2, 3, 3, 5}},
    };
    auto dir = cc::temp_file_path("sgl-undefined-types");
    auto ec = std::error_code();
    std::filesystem::create_directories(dir.c_str_materialize(), ec);
    for (auto const& c : cases)
    {
        for (auto const t : {target::hlsl_dx12, target::hlsl_vulkan})
        {
            auto const request = [&](sgl::emit::debug_info level)
            {
                return sgl::compile_to_text({.source = c.source,
                                             .source_name = "undefined.sgl",
                                             .entry_point = "run",
                                             .target = t,
                                             .native = sgl::emit::native_route::require,
                                             .native_debug_info = level});
            };
            auto const none = request(sgl::emit::debug_info::none);
            auto const full = request(sgl::emit::debug_info::full);
            REQUIRE(none.has_value()).dump("case", c.name).dump("error", none.has_error() ? none.error() : cc::string());
            REQUIRE(full.has_value()).dump("case", c.name).dump("error", full.has_error() ? full.error() : cc::string());
            auto leaves = undefined_leaves_of(full.value().text, "p");
            cc::sort(leaves);
            auto same_leaves = leaves.size() == c.undefined.size();
            for (auto k = isize(0); k < leaves.size() && same_leaves; ++k)
                same_leaves = leaves[k] == c.undefined[k];
            CHECK(same_leaves).dump("case", c.name).dump("program", full.value().text);
            if (t == target::hlsl_dx12)
            {
                CHECK(sgl_test::native::same<byte>(sgl_test::native::part_of(full.value().dxil, "DXIL"),
                                                   sgl_test::native::part_of(none.value().dxil, "DXIL")))
                    .dump("case", c.name);
                continue;
            }
            CHECK(sgl_test::native::same<u32>(sgl_test::native::without_lines(full.value().spirv),
                                              sgl_test::native::without_lines(none.value().spirv)))
                .dump("case", c.name);
            auto indexes = sgl_test::native::undefined_indexes_of(full.value().spirv, "p");
            CHECK(indexes.size() == c.undefined.size()).dump("case", c.name);
            auto adapter = cc::file_write_stream_adapter::create(cc::format("{}/{}.spv", dir, c.name));
            REQUIRE(adapter.has_value());
            auto stream = adapter.value().stream();
            REQUIRE(stream.write(cc::span<u32 const>(full.value().spirv).as_bytes()).has_value());
            REQUIRE(stream.flush().has_value());
        }
    }

#if defined(CC_OS_EMSCRIPTEN) || defined(CC_OS_IOS) || defined(CC_OS_TVOS)
    std::filesystem::remove_all(dir.c_str_materialize(), ec);
    SKIP("this platform runs no spirv-val, and has no std::system to start one with");
#else
#if defined(CC_OS_WINDOWS)
    auto const has_validator = std::system("spirv-val --version > NUL 2>&1") == 0;
#else
    auto const has_validator = std::system("spirv-val --version > /dev/null 2>&1") == 0;
#endif
    auto all_valid = true;
    for (auto const& c : cases)
    {
        auto const valid
            = !has_validator
           || std::system(cc::format("spirv-val --target-env vulkan1.3 --scalar-block-layout \"{}/{}.spv\"", dir, c.name)
                              .c_str_materialize())
                  == 0;
        CHECK(valid).dump("case", c.name);
        all_valid = all_valid && valid;
    }
    std::filesystem::remove_all(dir.c_str_materialize(), ec);
    if (!has_validator)
        SKIP("no spirv-val on the path");
    CHECK(all_valid);
#endif
}

// EMIT-298 beside EMIT-299: a narrowed load gives the same value a whole one's extract did, so the program's signed
// arithmetic over it keeps its mark, and a pass that runs it ahead of its branch still drops it.

namespace
{
constexpr auto k_signed_parts = R"(binding pass:
    ints: buffer[int4]
    sink: mut buffer[int]
@compute(64) fun marked(@thread_id id: int3){pass}:
    let v = pass.ints[id.x]
    pass.sink[id.x] = v.y * v.w - v.y
@compute(64) fun guarded(@thread_id id: int3){pass}:
    let v = pass.ints[id.x]
    let mut y = v.z
    if v.z != 2147483647:
        y = v.z + 1
    pass.sink[id.x] = y
)";

[[nodiscard]] isize count_in(cc::string_view text, cc::string_view part)
{
    auto count = isize(0);
    for (auto at = text.find(part); at >= 0; at = text.find(part, at + part.size()))
        ++count;
    return count;
}

/// How many results of `words` carry SPIR-V's `NoSignedWrap` decoration.
[[nodiscard]] isize no_signed_wraps_of(cc::span<u32 const> words)
{
    auto count = isize(0);
    for (auto at = isize(5); at < words.size(); at += isize(words[at] >> 16))
        count += (words[at] & 0xffffu) == 71 && words[at + 2] == 4469 ? 1 : 0; // OpDecorate NoSignedWrap
    return count;
}
} // namespace

TEST("sgl native dxil - a narrowed load's lanes feed signed arithmetic that keeps its nsw, unless run ahead of its "
     "branch (EMIT-298, EMIT-299)")
{
    for (auto const entry : {cc::string_view("marked"), cc::string_view("guarded")})
    {
        auto const e = sgl::compile_to_text({.source = k_signed_parts,
                                             .entry_point = entry,
                                             .target = target::hlsl_dx12,
                                             .native = sgl::emit::native_route::require});
        REQUIRE(e.has_value()).dump("entry", entry).dump("error", e.has_error() ? e.error() : cc::string());
        REQUIRE(!e.value().dxil.empty());
        auto const calls = calls_of(e.value().dxil);
        auto const& program = e.value().text;
        if (entry == "marked")
        {
            // `y` and `w` alone, each its own lane, and the product and difference over them marked
            check_loads(calls, {"marked", {{4, 1}, {12, 1}}}, "none");
            CHECK(count_in(program, "imul nsw %") == 1).dump("program", program);
            CHECK(count_in(program, "isub nsw %") == 1).dump("program", program);
        }
        else
        {
            // `z` alone, and `z + 1` a select's operand that runs for int.max too, so unmarked
            check_loads(calls, {"guarded", {{8, 1}}}, "none");
            CHECK(count_in(program, " = select %") == 1).dump("program", program);
            CHECK(count_in(program, " = iadd %") == 1).dump("program", program);
            CHECK(count_in(program, " nsw") == 0).dump("program", program);
        }
    }

    // SPIR-V reads a vector two lanes of which are read whole, and a lone lane as a scalar, and decorates the same
    // operations
    auto const marked = native_spirv_of(k_signed_parts, "marked");
    CHECK(four_lane_loads_of(marked) == 1);
    CHECK(no_signed_wraps_of(marked) == 2);
    auto const guarded = native_spirv_of(k_signed_parts, "guarded");
    CHECK(four_lane_loads_of(guarded) == 0);
    CHECK(no_signed_wraps_of(guarded) == 0);
}
