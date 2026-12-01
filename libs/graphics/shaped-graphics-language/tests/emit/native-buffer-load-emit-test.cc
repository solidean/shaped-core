#include "emit-test-support.hh"

#include <babel-data/shader/dxil_container.hh>
#include <babel-data/shader/llvm37.hh>
#include <babel-data/shader/llvm_bitstream.hh>
#include <clean-core/algorithm/sort.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>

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
                                           = sgl::check::feature_set(feature::shader_f16, feature::shader_int64))
{
    auto const e = sgl::compile_to_text({.source = source,
                                         .entry_point = entry,
                                         .target = target::hlsl_dx12,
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
