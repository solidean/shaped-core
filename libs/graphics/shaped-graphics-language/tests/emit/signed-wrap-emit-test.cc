#include "emit-test-support.hh"

#include <clean-core/container/map.hh>
#include <clean-core/platform/file_path.hh>
#include <clean-core/streams/file_stream.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>

#include <cstdlib>

using namespace sgl_test;
using sgl::emit::target;

// EMIT-299: SGL's own SPIR-V decorates a signed sum, difference, product and negation a program wrote
// `NoSignedWrap`, and its DXIL marks them `nsw` (the program text a native route writes from says ` nsw`; slib's tests
// read the DXIL itself through DXC). An unsigned operation never is, nor SGL's own arithmetic meant to wrap, nor an
// operation a pass ran where the program's branch did not, nor a left shift until the overflow checks exist.

namespace
{
/// Every operation EMIT-299 marks, over ints, shorts and longs, and the same over their unsigned twins.
constexpr cc::string_view k_operations = "require shader_int16\n"
                                         "require shader_int64\n"
                                         "\n"
                                         "binding io:\n"
                                         "    ints: mut buffer[int]\n"
                                         "    uints: mut buffer[uint]\n"
                                         "    shorts: mut buffer[short2]\n"
                                         "    longs: mut buffer[long]\n"
                                         "\n"
                                         "@compute(64) fun signed_ops(@thread_id id: int3){io}:\n"
                                         "    let a = io.ints[id.x]\n"
                                         "    let b = io.ints[id.x + 1]\n"
                                         "    io.ints[0] = a + b\n"
                                         "    io.ints[1] = a - b\n"
                                         "    io.ints[2] = a * b\n"
                                         "    io.ints[3] = -a\n"
                                         "    io.ints[4] = a << b\n"
                                         "\n"
                                         "@compute(64) fun unsigned_ops(@thread_id id: int3){io}:\n"
                                         "    let a = io.uints[id.x]\n"
                                         "    let b = io.uints[id.x + 1]\n"
                                         "    io.uints[0] = a + b\n"
                                         "    io.uints[1] = a - b\n"
                                         "    io.uints[2] = a * b\n"
                                         "    io.uints[3] = a << b\n"
                                         "\n"
                                         "@compute(64) fun narrow_and_wide(@thread_id id: int3){io}:\n"
                                         "    let s = io.shorts[id.x]\n"
                                         "    io.shorts[0] = short2(s.x + s.y, -s.x)\n"
                                         "    let l = io.longs[id.x]\n"
                                         "    io.longs[0] = l * l - (l << 3)\n";

/// SGL's own arithmetic: an inclusive range's counter, `abs`, and an int multiplied by its most negative value, which
/// the shift it becomes overflows where the product does not.
constexpr cc::string_view k_internal = "binding io:\n"
                                       "    ints: mut buffer[int]\n"
                                       "    floats: mut buffer[float]\n"
                                       "\n"
                                       "@compute(64) fun inclusive_counter(@thread_id id: int3){io}:\n"
                                       "    let first = io.ints[0]\n"
                                       "    let last = io.ints[1]\n"
                                       "    let mut total = 0.0\n"
                                       "    for i in first ..= last:\n"
                                       "        total += io.floats[i]\n"
                                       "    io.floats[id.x] = total\n"
                                       "\n"
                                       "@compute(64) fun absolute(@thread_id id: int3){io}:\n"
                                       "    io.ints[id.x] = abs(io.ints[id.x + 1])\n"
                                       "\n"
                                       "@compute(64) fun by_most_negative(@thread_id id: int3){io}:\n"
                                       "    let a = io.ints[id.x]\n"
                                       "    io.ints[0] = a * (-2147483647 - 1)\n"
                                       "    io.ints[1] = a * 8\n";

/// Atomic sums and differences of an int, which wrap (EVAL-93), plainly and on a nonuniform element of a binding array,
/// whose stand-in a device with `nonuniform_atomic_workaround` compiles to (EMIT-266).
constexpr cc::string_view k_atomics = "require binding_arrays\n"
                                      "\n"
                                      "binding io:\n"
                                      "    counters: mut buffer[atomic[int]]\n"
                                      "    regions: mut buffer[atomic[int]][2]\n"
                                      "    picks: buffer[int]\n"
                                      "    ints: mut buffer[int]\n"
                                      "\n"
                                      "@compute(64) fun plain(@thread_id id: int3){io}:\n"
                                      "    io.ints[0] = io.counters[0].add(5)\n"
                                      "    io.ints[1] = io.counters[1].subtract(7)\n"
                                      "\n"
                                      "@compute(64) fun stand_in(@thread_id id: int3){io}:\n"
                                      "    let i = io.picks[id.x]\n"
                                      "    io.ints[0] = io.regions[nonuniform i][0].add(5)\n"
                                      "    io.ints[1] = io.regions[nonuniform i][1].subtract(7)\n";

/// A sum the program guards by a branch, which the native routes may run ahead of it as a select of two values.
constexpr cc::string_view k_guarded = "binding io:\n"
                                      "    ints: mut buffer[int]\n"
                                      "\n"
                                      "@compute(64) fun guarded(@thread_id id: int3){io}:\n"
                                      "    let x = io.ints[id.x]\n"
                                      "    let mut y = x\n"
                                      "    if x != 2147483647:\n"
                                      "        y = x + 1\n"
                                      "    io.ints[id.x] = y\n";

[[nodiscard]] cc::result<sgl::emitted_source, cc::string> native_of(cc::string_view source, cc::string_view entry, target t)
{
    return sgl::compile_to_text(
        {.source = source, .entry_point = entry, .target = t, .native = sgl::emit::native_route::require});
}

constexpr u32 k_op_type_int = 21;
constexpr u32 k_op_decorate = 71;
constexpr u32 k_decoration_no_signed_wrap = 4469;

/// One integer operation of a SPIR-V module: its opcode, its type's width and signedness, and whether it never wraps.
struct integer_op
{
    u32 opcode = 0;
    u32 width = 0;
    bool is_signed = false;
    bool no_signed_wrap = false;
};

/// The opcodes EMIT-299 decorates, OpSNegate, OpIAdd, OpISub and OpIMul, and OpShiftLeftLogical, which it leaves.
[[nodiscard]] bool is_marked_kind(u32 opcode)
{
    return opcode == 126 || opcode == 128 || opcode == 130 || opcode == 132 || opcode == 196;
}

/// Every operation of the marked kinds in `words`, in module order; a vector's type is read through its component.
[[nodiscard]] cc::vector<integer_op> integer_ops(cc::span<u32 const> words)
{
    struct int_type
    {
        u32 width = 0;
        bool is_signed = false;
    };
    auto ints = cc::map<u32, int_type>();
    auto decorated = cc::map<u32, bool>();
    auto vectors = cc::map<u32, u32>();
    for (auto at = isize(5); at < words.size(); at += isize(words[at] >> 16))
    {
        auto const opcode = words[at] & 0xffffu;
        if (opcode == k_op_type_int)
            ints[words[at + 1]] = {.width = words[at + 2], .is_signed = words[at + 3] != 0};
        else if (opcode == 23) // OpTypeVector
            vectors[words[at + 1]] = words[at + 2];
        else if (opcode == k_op_decorate && words[at + 2] == k_decoration_no_signed_wrap)
            decorated[words[at + 1]] = true;
    }
    auto ops = cc::vector<integer_op>();
    for (auto at = isize(5); at < words.size(); at += isize(words[at] >> 16))
    {
        auto const opcode = words[at] & 0xffffu;
        if (!is_marked_kind(opcode))
            continue;
        auto type = words[at + 1];
        if (auto const* const element = vectors.get_ptr(type))
            type = *element;
        auto const* const t = ints.get_ptr(type);
        if (t == nullptr)
            continue;
        ops.push_back({.opcode = opcode,
                       .width = t->width,
                       .is_signed = t->is_signed,
                       .no_signed_wrap = decorated.contains(words[at + 2])});
    }
    return ops;
}

/// How many of `ops` are of `opcode` and `width`, signed as `is_signed`, and marked as `marked`.
[[nodiscard]] isize count_of(cc::span<integer_op const> ops, u32 opcode, u32 width, bool is_signed, bool marked)
{
    auto n = isize(0);
    for (auto const& o : ops)
        n += o.opcode == opcode && o.width == width && o.is_signed == is_signed && o.no_signed_wrap == marked ? 1 : 0;
    return n;
}

/// How often `part` stands in `text`.
[[nodiscard]] isize occurrences(cc::string_view text, cc::string_view part)
{
    auto count = isize(0);
    for (auto at = text.find(part); at >= 0; at = text.find(part, at + part.size()))
        ++count;
    return count;
}

[[nodiscard]] isize marked(cc::span<integer_op const> ops)
{
    auto n = isize(0);
    for (auto const& o : ops)
        n += o.no_signed_wrap ? 1 : 0;
    return n;
}

[[nodiscard]] bool has_spirv_val()
{
#if defined(CC_OS_EMSCRIPTEN) || defined(CC_OS_IOS) || defined(CC_OS_TVOS)
    return false;
#elif defined(CC_OS_WINDOWS)
    return std::system("spirv-val --version > NUL 2>&1") == 0;
#else
    return std::system("spirv-val --version > /dev/null 2>&1") == 0;
#endif
}

/// Whether spirv-val takes `words` for the Vulkan 1.3 SGL writes for; only where `has_spirv_val`.
[[nodiscard]] bool spirv_val_takes(cc::span<u32 const> words, cc::string_view name)
{
#if defined(CC_OS_EMSCRIPTEN) || defined(CC_OS_IOS) || defined(CC_OS_TVOS)
    (void)words;
    (void)name;
    return true;
#else
    auto const path = cc::temp_file_path(cc::format("sgl-signed-wrap-{}", name), ".spv");
    {
        auto adapter = cc::file_write_stream_adapter::create(path);
        REQUIRE(adapter.has_value());
        auto stream = adapter.value().stream();
        REQUIRE(stream.write(words.as_bytes()).has_value());
        REQUIRE(stream.flush().has_value());
    }
    auto command = cc::format("spirv-val --target-env vulkan1.3 --scalar-block-layout \"{}\"", path);
    auto const takes = std::system(command.c_str_materialize()) == 0;
    (void)cc::remove_file(path);
    return takes;
#endif
}

[[nodiscard]] cc::vector<integer_op> spirv_ops_of(cc::string_view source, cc::string_view entry)
{
    auto const e = native_of(source, entry, target::hlsl_vulkan);
    REQUIRE(e.has_value()).dump("entry", entry).dump("error", e.has_error() ? e.error() : cc::string());
    if (has_spirv_val())
        CHECK(spirv_val_takes(e.value().spirv, entry)).dump("entry", entry);
    return integer_ops(e.value().spirv);
}

[[nodiscard]] cc::string dxil_program_of(cc::string_view source, cc::string_view entry)
{
    auto const e = native_of(source, entry, target::hlsl_dx12);
    REQUIRE(e.has_value()).dump("entry", entry).dump("error", e.has_error() ? e.error() : cc::string());
    REQUIRE(!e.value().dxil.empty());
    return e.value().text;
}
} // namespace

TEST("sgl emit - SGL's SPIR-V decorates a signed sum, difference, product and negation NoSignedWrap, and no shift "
     "(EMIT-299)")
{
    auto const ops = spirv_ops_of(k_operations, "signed_ops");
    CHECK(count_of(ops, 128, 32, true, true) >= 1);  // OpIAdd
    CHECK(count_of(ops, 130, 32, true, true) == 1);  // OpISub
    CHECK(count_of(ops, 132, 32, true, true) == 1);  // OpIMul
    CHECK(count_of(ops, 126, 32, true, true) == 1);  // OpSNegate
    CHECK(count_of(ops, 196, 32, true, false) == 1); // OpShiftLeftLogical, left as DXC leaves it
    // the index `id.x + 1` is a program's int sum too, so marked; no signed operation but the shift is left unmarked
    for (auto const& o : ops)
    {
        auto const is_marked_where_signed = !o.is_signed || o.no_signed_wrap || o.opcode == 196;
        CHECK(is_marked_where_signed).dump("opcode", o.opcode);
    }
}

TEST("sgl emit - SGL's SPIR-V leaves an unsigned operation undecorated, since a uint wraps (EMIT-299)")
{
    auto const ops = spirv_ops_of(k_operations, "unsigned_ops");
    CHECK(count_of(ops, 128, 32, false, false) >= 1);
    CHECK(count_of(ops, 130, 32, false, false) == 1);
    CHECK(count_of(ops, 132, 32, false, false) == 1);
    CHECK(count_of(ops, 196, 32, false, false) == 1);
    // the index `id.x + 1` is an int's, so the one marked
    for (auto const& o : ops)
    {
        auto const is_unmarked_where_unsigned = o.is_signed || !o.no_signed_wrap;
        CHECK(is_unmarked_where_unsigned).dump("opcode", o.opcode);
    }
}

TEST("sgl emit - a short's and a long's signed operations are decorated as an int's (EMIT-299)")
{
    auto const ops = spirv_ops_of(k_operations, "narrow_and_wide");
    CHECK(count_of(ops, 128, 16, true, true) == 1);
    CHECK(count_of(ops, 126, 16, true, true) == 1);
    CHECK(count_of(ops, 132, 64, true, true) == 1);
    CHECK(count_of(ops, 130, 64, true, true) == 1);
    CHECK(count_of(ops, 196, 64, true, false) == 1);
}

TEST("sgl emit - an inclusive range's counter steps as a uint, so its last step past the largest int is defined "
     "(EMIT-299)")
{
    // the back edge steps before it tests, so the step after `last` is formed and never read
    auto const ops = spirv_ops_of(k_internal, "inclusive_counter");
    CHECK(marked(ops) == 0);
    CHECK(count_of(ops, 128, 32, true, false) == 0);
    CHECK(count_of(ops, 128, 32, false, false) == 1);
    auto const program = dxil_program_of(k_internal, "inclusive_counter");
    CHECK(occurrences(program, " nsw") == 0).dump("program", program);
}

TEST("sgl emit - abs is the target's own, and a multiply written as a shift is no longer marked (EMIT-299)")
{
    auto const absolute = spirv_ops_of(k_internal, "absolute");
    CHECK(count_of(absolute, 126, 32, true, true) == 0);
    auto const absolute_program = dxil_program_of(k_internal, "absolute");
    CHECK(occurrences(absolute_program, "ineg") == 0).dump("program", absolute_program);

    // `a * int.min` and `a * 8` are shifts, which are never marked, so neither keeps the product's mark
    auto const ops = spirv_ops_of(k_internal, "by_most_negative");
    CHECK(count_of(ops, 196, 32, true, false) == 2);
    CHECK(marked(ops) == 0);
    auto const program = dxil_program_of(k_internal, "by_most_negative");
    CHECK(occurrences(program, "shift_left %") == 2).dump("program", program);
    CHECK(occurrences(program, " nsw") == 0).dump("program", program);
}

TEST("sgl emit - a sum a pass runs ahead of the branch that guarded it is no longer marked (EMIT-299)")
{
    // `x + 1` behind `x != int.max` runs for every x once it is a select of two values, int.max among them
    auto const program = dxil_program_of(k_guarded, "guarded");
    CHECK(occurrences(program, " = select %") == 1).dump("program", program);
    CHECK(occurrences(program, " = iadd %") == 1).dump("program", program);
    CHECK(occurrences(program, " nsw") == 0).dump("program", program);
    auto const ops = spirv_ops_of(k_guarded, "guarded");
    CHECK(count_of(ops, 128, 32, true, false) == 1);
    CHECK(marked(ops) == 0);
}

TEST("sgl emit - the DXIL route's program marks a signed operation nsw, but a shift, and an unsigned one not "
     "(EMIT-299)")
{
    auto const signed_program = dxil_program_of(k_operations, "signed_ops");
    CHECK(occurrences(signed_program, "iadd nsw %") >= 1).dump("program", signed_program);
    CHECK(occurrences(signed_program, "isub nsw %") == 1).dump("program", signed_program);
    CHECK(occurrences(signed_program, "imul nsw %") == 1).dump("program", signed_program);
    CHECK(occurrences(signed_program, "ineg nsw %") == 1).dump("program", signed_program);
    CHECK(occurrences(signed_program, "shift_left nsw %") == 0).dump("program", signed_program);
    CHECK(occurrences(signed_program, ": i32 = shift_left %") == 1).dump("program", signed_program);
    auto const unsigned_program = dxil_program_of(k_operations, "unsigned_ops");
    CHECK(occurrences(unsigned_program, ": u32 = iadd %") == 1).dump("program", unsigned_program);
    CHECK(occurrences(unsigned_program, ": u32 = isub %") == 1).dump("program", unsigned_program);
    CHECK(occurrences(unsigned_program, ": u32 = imul %") == 1).dump("program", unsigned_program);
    CHECK(occurrences(unsigned_program, ": u32 = shift_left %") == 1).dump("program", unsigned_program);
    CHECK(occurrences(unsigned_program, ": u32 = iadd nsw") == 0).dump("program", unsigned_program);
}

TEST("sgl emit - an atomic add or subtract of an int, and its stand-in, carry no NoSignedWrap and no nsw (EVAL-93, "
     "EMIT-299)")
{
    for (auto const workaround : {false, true})
    {
        auto device = sgl::check::feature_set();
        device.set(sgl::check::feature::binding_arrays);
        if (workaround)
            device.set(sgl::check::feature::nonuniform_atomic_workaround);
        for (auto const entry : {cc::string_view("plain"), cc::string_view("stand_in")})
        {
            for (auto const t : {target::hlsl_vulkan, target::hlsl_dx12})
            {
                auto const e = sgl::compile_to_text({.source = k_atomics,
                                                     .entry_point = entry,
                                                     .target = t,
                                                     .device_features = device,
                                                     .native = sgl::emit::native_route::require});
                REQUIRE(e.has_value()).dump("entry", entry).dump("error", e.has_error() ? e.error() : cc::string());
                if (t == target::hlsl_vulkan)
                {
                    // no decoration names an atomic, nor anything the stand-in computes
                    auto decorations = isize(0);
                    auto const words = cc::span<u32 const>(e.value().spirv);
                    for (auto at = isize(5); at < words.size(); at += isize(words[at] >> 16))
                        decorations
                            += (words[at] & 0xffffu) == k_op_decorate && words[at + 2] == k_decoration_no_signed_wrap
                                 ? 1
                                 : 0;
                    CHECK(decorations == 0).dump("entry", entry).dump("workaround", workaround);
                }
                else
                    CHECK(occurrences(e.value().text, " nsw") == 0)
                        .dump("entry", entry)
                        .dump("workaround", workaround)
                        .dump("program", e.value().text);
            }
        }
    }
}

TEST("sgl emit - a product the flat discard of EMIT-296 runs ahead of its branch is no longer marked (EMIT-299)")
{
    // `k * 3` behind `k > 0` runs for every k once the arm's discard takes the branch's condition; the same product
    // ahead of any branch keeps its mark
    constexpr cc::string_view k_discards = "struct varyings:\n"
                                           "    @position position: hpos4\n"
                                           "    @interpolate(.flat) layers: int\n"
                                           "\n"
                                           "@pixel fun guarded_ps(p: varyings) -> float4:\n"
                                           "    let k = p.layers\n"
                                           "    if k > 0:\n"
                                           "        if k * 3 > 7 => discard\n"
                                           "    return float4(1.0)\n"
                                           "\n"
                                           "@pixel fun plain_ps(p: varyings) -> float4:\n"
                                           "    let k = p.layers\n"
                                           "    if k * 3 > 7 => discard\n"
                                           "    return float4(1.0)\n";
    auto const guarded = dxil_program_of(k_discards, "guarded_ps");
    CHECK(occurrences(guarded, " = imul %") == 1).dump("program", guarded);
    CHECK(occurrences(guarded, " nsw") == 0).dump("program", guarded);
    auto const plain = dxil_program_of(k_discards, "plain_ps");
    CHECK(occurrences(plain, "imul nsw %") == 1).dump("program", plain);
}
