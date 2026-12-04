#include <clean-core/algorithm/sort.hh>
#include <clean-core/record/log.hh>
#include <clean-core/streams/file_stream.hh>
#include <clean-core/string/format.hh>
#include <nexus/source_root.hh>
#include <nexus/test.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>
#include <shaped-shader-compiler-dxc/compiler.hh>

#include <filesystem>

using namespace cc::primitive_defines;

// EMIT-257: the debug module SGL's DXIL carries beside its program, as DXC's own tools read it.
// No debugger runs here, so DXC's validator and disassembler stand in for PIX: they read the same part.

namespace
{
// line 7 is a statement of an inlined function, and line 12 the call that inlined it
constexpr cc::string_view k_lines = "binding work:\n"                                   // 1
                                    "    values: mut buffer[float]\n"                   // 2
                                    "\n"                                                // 3
                                    "fun clamped(x: float) -> float:\n"                 // 4
                                    "    let mut y = x\n"                               // 5
                                    "    if y > 1.0:\n"                                 // 6
                                    "        y = y * 0.5\n"                             // 7
                                    "    return y\n"                                    // 8
                                    "\n"                                                // 9
                                    "@compute(1) fun run(@thread_id id: int3){work}:\n" // 10
                                    "    let x = work.values[0]\n"                      // 11
                                    "    work.values[1] = clamped(x)\n";                // 12

/// A vector local read whole, which a debugger shows lane by lane; one read by its lanes alone the legalizer splits.
constexpr cc::string_view k_vectors = "binding work:\n"
                                      "    values: mut buffer[float]\n"
                                      "\n"
                                      "@compute(1) fun run(@thread_id id: int3){work}:\n"
                                      "    let v = float3(work.values[0], work.values[1], 2.0)\n"
                                      "    work.values[2] = dot(v, v)\n";

[[nodiscard]] u32 u32_at(cc::span<byte const> bytes, isize at)
{
    return u32(bytes[at]) | u32(bytes[at + 1]) << 8 | u32(bytes[at + 2]) << 16 | u32(bytes[at + 3]) << 24;
}

/// A container holding only part `name` of `container`, as its program: what DXC's disassembly reads a debug module in.
[[nodiscard]] cc::vector<byte> part_as_program(cc::span<byte const> container, cc::string_view name)
{
    auto body = cc::span<byte const>();
    for (auto k = u32(0); k < u32_at(container, 28); ++k)
    {
        auto const at = isize(u32_at(container, 32 + 4 * isize(k)));
        if (container[at] == byte(name[0]) && container[at + 1] == byte(name[1]) && container[at + 2] == byte(name[2])
            && container[at + 3] == byte(name[3]))
            body = container.subspan({.offset = at + 8, .size = isize(u32_at(container, at + 4))});
    }
    auto out = cc::vector<byte>();
    if (body.empty())
        return out;
    auto const word = [&](u32 v)
    {
        for (auto s = 0; s < 32; s += 8)
            out.push_back(byte(v >> s));
    };
    auto const header = u32(32 + 4);
    out.push_back(byte('D'));
    out.push_back(byte('X'));
    out.push_back(byte('B'));
    out.push_back(byte('C'));
    for (auto i = 0; i < 16; ++i)
        out.push_back(byte(0));
    word(1);
    word(u32(header + 8 + body.size()));
    word(1);
    word(header);
    for (auto const c : cc::string_view("DXIL"))
        out.push_back(byte(c));
    word(u32(body.size()));
    for (auto const b : body)
        out.push_back(b);
    return out;
}

[[nodiscard]] cc::string read_file(cc::string_view path)
{
    auto adapter = cc::file_read_stream_adapter::open(path);
    REQUIRE(adapter.has_value());
    auto stream = adapter.value().stream();
    auto bytes = stream.read_all();
    REQUIRE(bytes.has_value());
    return cc::string(cc::string_view(reinterpret_cast<char const*>(bytes.value().data()), bytes.value().size()));
}

[[nodiscard]] cc::vector<cc::string> files_under(cc::string_view root)
{
    namespace fs = std::filesystem;
    auto found = cc::vector<cc::string>();
    for (auto const& e : fs::recursive_directory_iterator(fs::path(root.data(), root.data() + root.size())))
        if (e.is_regular_file() && e.path().extension() == ".sgl")
            found.push_back(cc::string(e.path().generic_string().c_str()));
    cc::sort(found);
    return found;
}

/// The metadata node `!id` refers to after `field`, as in `scope: !12`; -1 where the node names none.
[[nodiscard]] isize referenced(cc::string_view node, cc::string_view field)
{
    auto at = node.find(field);
    if (at < 0)
        return -1;
    at += field.size();
    auto id = isize(-1);
    for (; at < node.size() && node[at] >= '0' && node[at] <= '9'; ++at)
        id = (id < 0 ? 0 : id * 10) + (node[at] - '0');
    return id;
}

/// What LLVM's verifier refuses of a debug module's scopes, which D3D12's debug layer and NVIDIA's driver run on it and
/// DXC's validator does not: a location in an inlined function's scope with no `inlinedAt` (EMIT-257), and an
/// `llvm.dbg.*` whose location stands in another subprogram than its variable (EMIT-267). Read off DXC's disassembly.
/// Also a subprogram without a linkageName, which LLVM allows and NVIDIA's driver 621 ends the process on
/// (docs/bugs-external/nvidia-d3d12-inlined-function-debug-info-without-linkage-name-ends-process).
[[nodiscard]] cc::vector<cc::string> scope_problems(cc::string_view t)
{
    // each metadata node's text, by its number
    auto nodes = cc::vector<cc::string_view>();
    for (auto at = isize(0); at < t.size();)
    {
        auto end = t.find('\n', at);
        if (end < 0)
            end = t.size();
        auto const line = t.subview(cc::start_end{at, end});
        at = end + 1;
        if (!line.starts_with('!'))
            continue;
        auto const id = referenced(line, "!");
        auto const equals = line.find(" = ");
        if (id < 0 || equals < 0)
            continue;
        auto body = line.subview(equals + 3);
        if (body.starts_with("distinct "))
            body = body.subview(9);
        while (nodes.size() <= id)
            nodes.push_back(cc::string_view());
        nodes[id] = body;
    }
    auto const node = [&](isize id) { return id >= 0 && id < nodes.size() ? nodes[id] : cc::string_view(); };
    auto const subprogram_of = [&](isize scope)
    {
        for (auto steps = 0; scope >= 0 && steps < 256; ++steps)
        {
            if (node(scope).starts_with("!DISubprogram("))
                return scope;
            scope = referenced(node(scope), "scope: !");
        }
        return isize(-1);
    };
    auto const name_of = [&](isize id)
    {
        auto const n = node(id);
        auto const at = n.find("name: \"");
        return at < 0 ? cc::string_view("?") : n.subview(cc::start_end{at + 7, n.find('"', at + 7)});
    };

    auto problems = cc::vector<cc::string>();
    for (auto id = isize(0); id < nodes.size(); ++id)
        if (nodes[id].starts_with("!DISubprogram(") && !nodes[id].contains("linkageName: \""))
            problems.push_back(cc::format("!{} = {}: a subprogram without a linkageName", id, nodes[id]));
    for (auto id = isize(0); id < nodes.size(); ++id)
        if (nodes[id].starts_with("!DILocation(") && !nodes[id].contains("inlinedAt:"))
        {
            // the entry point's subprogram names its function, and an inlined one's names none
            auto const function = subprogram_of(referenced(nodes[id], "scope: !"));
            if (function >= 0 && !node(function).contains("function:"))
                problems.push_back(
                    cc::format("!{} = {}: in {}'s scope, with no inlinedAt", id, nodes[id], name_of(function)));
        }
    for (auto at = t.find("call void @llvm.dbg."); at >= 0; at = t.find("call void @llvm.dbg.", at + 1))
    {
        auto end = t.find('\n', at);
        if (end < 0)
            end = t.size();
        auto const call = t.subview(cc::start_end{at, end});
        // `(metadata <value>, [i64 0,] metadata !variable, metadata !expression), !dbg !location`
        auto const location = referenced(call, "!dbg !");
        auto const expression = call.find(", metadata !");
        auto const variable = expression < 0 ? isize(-1) : referenced(call.subview(expression), "metadata !");
        if (location < 0 || variable < 0)
            continue;
        auto const of_variable = subprogram_of(referenced(node(variable), "scope: !"));
        auto const of_location = subprogram_of(referenced(node(location), "scope: !"));
        if (of_variable != of_location)
            problems.push_back(cc::format("{}'s variable `{}` stated in {}'s scope: {}", name_of(of_variable),
                                          name_of(variable), name_of(of_location), call));
    }
    return problems;
}

/// The text of metadata node `!id` in DXC's disassembly `t`, empty where it holds none.
[[nodiscard]] cc::string_view node_of(cc::string_view t, isize id)
{
    auto const key = cc::format("\n!{} = ", id);
    auto const at = t.find(key);
    if (at < 0)
        return {};
    auto end = t.find('\n', at + 1);
    if (end < 0)
        end = t.size();
    return t.subview(cc::start_end{at + 1, end});
}

/// The line of each `llvm.dbg.*` call's location that states variable `name`, in the order the calls stand.
[[nodiscard]] cc::vector<isize> lines_stating(cc::string_view t, cc::string_view name)
{
    auto lines = cc::vector<isize>();
    for (auto at = t.find("call void @llvm.dbg."); at >= 0; at = t.find("call void @llvm.dbg.", at + 1))
    {
        auto end = t.find('\n', at);
        if (end < 0)
            end = t.size();
        auto const call = t.subview(cc::start_end{at, end});
        auto const expression = call.find(", metadata !");
        auto const variable = expression < 0 ? isize(-1) : referenced(call.subview(expression), "metadata !");
        if (variable < 0 || !node_of(t, variable).contains(cc::format("name: \"{}\"", name)))
            continue;
        lines.push_back(referenced(node_of(t, referenced(call, "!dbg !")), "line: "));
    }
    return lines;
}

/// Whether `lines` holds `line`.
[[nodiscard]] bool holds(cc::span<isize const> lines, isize line)
{
    for (auto const l : lines)
        if (l == line)
            return true;
    return false;
}

/// The disassembly of the debug module `source`'s entry point `entry` compiles to at `level`, after the validator.
[[nodiscard]] cc::string debug_module_of(ssc::dxc::compiler const& compiler,
                                         cc::string_view source,
                                         cc::string_view entry,
                                         sgl::emit::debug_info level)
{
    auto const e = sgl::compile_to_text({.source = source,
                                         .source_name = "scopes.sgl",
                                         .entry_point = entry,
                                         .target = sgl::emit::target::hlsl_dx12,
                                         .native = sgl::emit::native_route::require,
                                         .native_debug_info = level});
    REQUIRE(e.has_value()).dump("error", e.has_error() ? e.error() : cc::string());
    auto const refused = compiler.validate(e.value().dxil);
    CHECK(!refused.has_value()).dump("validator", refused.value_or(cc::string()));
    auto const text = compiler.disassemble(part_as_program(e.value().dxil, "ILDB"));
    REQUIRE(text.has_value()).dump("error", text.has_error() ? text.error().to_string() : cc::string());
    return text.value();
}
} // namespace

TEST("slib - SGL's DXIL with its line table passes the validator, and DXC reads each .sgl line out of it (EMIT-257)")
{
    auto compiler = ssc::dxc::compiler::create();
    if (compiler.has_error())
        SKIP("no DXC");
    auto const e = sgl::compile_to_text({.source = k_lines,
                                         .source_name = "lines.sgl",
                                         .entry_point = "run",
                                         .target = sgl::emit::target::hlsl_dx12,
                                         .native = sgl::emit::native_route::require,
                                         .native_debug_info = sgl::emit::debug_info::lines});
    REQUIRE(e.has_value());
    auto const refused = compiler.value().validate(e.value().dxil);
    CHECK(!refused.has_value()).dump("validator", refused.value_or(cc::string()));

    auto const debug = part_as_program(e.value().dxil, "ILDB");
    REQUIRE(!debug.empty());
    auto const text = compiler.value().disassemble(debug);
    REQUIRE(text.has_value()).dump("error", text.has_error() ? text.error().to_string() : cc::string());
    auto const& t = text.value();
    // the entry point's own lines, and the inlined statement in its own scope, inlined at the call
    CHECK(t.contains("; line:11"));
    CHECK(t.contains("; line:12"));
    CHECK(t.contains("fmul fast float"));
    CHECK(t.contains("!DILocation(line: 7, scope:"));
    CHECK(t.contains("inlinedAt:"));
    CHECK(t.contains("distinct !DILocation(line: 12, scope:"));
    CHECK(t.contains("!DIFile(filename: \"lines.sgl\""));
    // the source itself, so PIX shows the line without the file
    CHECK(t.contains("!dx.source.contents"));
    CHECK(t.contains("fun clamped(x: float) -> float:"));
}

TEST("slib - SGL's DXIL with its variables passes the validator, and DXC reads each variable out of it (EMIT-267)")
{
    auto compiler = ssc::dxc::compiler::create();
    if (compiler.has_error())
        SKIP("no DXC");
    auto const e = sgl::compile_to_text({.source = k_lines,
                                         .source_name = "lines.sgl",
                                         .entry_point = "run",
                                         .target = sgl::emit::target::hlsl_dx12,
                                         .native = sgl::emit::native_route::require,
                                         .native_debug_info = sgl::emit::debug_info::full});
    REQUIRE(e.has_value());
    auto const refused = compiler.value().validate(e.value().dxil);
    CHECK(!refused.has_value()).dump("validator", refused.value_or(cc::string()));

    auto const debug = part_as_program(e.value().dxil, "ILDB");
    REQUIRE(!debug.empty());
    auto const text = compiler.value().disassemble(debug);
    REQUIRE(text.has_value()).dump("error", text.has_error() ? text.error().to_string() : cc::string());
    auto const& t = text.value();
    // each variable stated by `llvm.dbg.value`, and clamped's own in clamped's scope
    CHECK(t.contains("call void @llvm.dbg.value(metadata"));
    CHECK(t.contains("!DILocalVariable(tag: DW_TAG_auto_variable, name: \"x\""));
    CHECK(t.contains("!DILocalVariable(tag: DW_TAG_auto_variable, name: \"y\""));
    CHECK(t.contains("!DISubprogram(name: \"clamped\""));
    // the `if` arm's statement stands in a block of clamped's own
    CHECK(t.contains("!DILexicalBlock(scope:"));

    // a vector is stated by its lanes, each a piece of the variable, as DXC states HLSL's
    auto const vectors = sgl::compile_to_text({.source = k_vectors,
                                               .source_name = "vectors.sgl",
                                               .entry_point = "run",
                                               .target = sgl::emit::target::hlsl_dx12,
                                               .native = sgl::emit::native_route::require,
                                               .native_debug_info = sgl::emit::debug_info::full});
    REQUIRE(vectors.has_value());
    CHECK(!compiler.value().validate(vectors.value().dxil).has_value());
    auto const pieces = compiler.value().disassemble(part_as_program(vectors.value().dxil, "ILDB"));
    REQUIRE(pieces.has_value());
    CHECK(pieces.value().contains("name: \"v\""));
    CHECK(pieces.value().contains("!DIExpression(DW_OP_bit_piece, 64, 32)"));
    CHECK(pieces.value().contains("name: \"vector<float, 3>\""));

    // an array indexed at run time stays in memory, which `llvm.dbg.declare` names whole, as DXC's does
    auto const table = sgl::compile_to_text({.source = "binding work:\n"
                                                       "    values: mut buffer[float]\n"
                                                       "\n"
                                                       "@compute(1) fun run(@thread_id id: int3){work}:\n"
                                                       "    @indexed(.memory) let mut table = [work.values[0], "
                                                       "work.values[1], 2.0]\n"
                                                       "    table[id.x % 3] = 5.0\n"
                                                       "    work.values[3] = table[(id.x + 1) % 3]\n",
                                             .source_name = "table.sgl",
                                             .entry_point = "run",
                                             .target = sgl::emit::target::hlsl_dx12,
                                             .native = sgl::emit::native_route::require,
                                             .native_debug_info = sgl::emit::debug_info::full});
    REQUIRE(table.has_value()).dump("error", table.has_error() ? table.error() : cc::string());
    CHECK(!compiler.value().validate(table.value().dxil).has_value());
    auto const declared = compiler.value().disassemble(part_as_program(table.value().dxil, "ILDB"));
    REQUIRE(declared.has_value());
    CHECK(declared.value().contains("call void @llvm.dbg.declare(metadata [3 x float]*"));
    CHECK(declared.value().contains("name: \"table\""));
}

TEST("slib - SGL's DXIL at full narrows a buffer load as without debug info, passes the validator, and states its "
     "variable by the lanes loaded (EMIT-267, EMIT-298)")
{
    auto compiler = ssc::dxc::compiler::create();
    if (compiler.has_error())
        SKIP("no DXC");
    constexpr cc::string_view source = "binding work:\n"
                                       "    vectors: buffer[float4]\n"
                                       "    sink: mut buffer[float]\n"
                                       "\n"
                                       "@compute(64) fun run(@thread_id id: int3){work}:\n"
                                       "    let v = work.vectors[id.x]\n"
                                       "    work.sink[id.x] = v.x + v.y\n";
    auto const request = [&](sgl::emit::debug_info level)
    {
        return sgl::compile_to_text({.source = source,
                                     .source_name = "parts.sgl",
                                     .entry_point = "run",
                                     .target = sgl::emit::target::hlsl_dx12,
                                     .native = sgl::emit::native_route::require,
                                     .native_debug_info = level});
    };
    auto const none = request(sgl::emit::debug_info::none);
    auto const full = request(sgl::emit::debug_info::full);
    REQUIRE(none.has_value());
    REQUIRE(full.has_value()).dump("error", full.has_error() ? full.error() : cc::string());
    auto const refused = compiler.value().validate(full.value().dxil);
    CHECK(!refused.has_value()).dump("validator", refused.value_or(cc::string()));

    // the program is the same: one load of the first two lanes
    auto const program = compiler.value().disassemble(part_as_program(full.value().dxil, "DXIL"));
    auto const without = compiler.value().disassemble(part_as_program(none.value().dxil, "DXIL"));
    REQUIRE(program.has_value());
    REQUIRE(without.has_value());
    CHECK(program.value() == without.value());
    CHECK(program.value().contains("@dx.op.rawBufferLoad.f32(")).dump("program", program.value());
    CHECK(program.value().contains(", i8 3, ")).dump("program", program.value());
    CHECK(!program.value().contains(", i8 15, ")).dump("program", program.value());

    // `v` is stated by the two lanes loaded; its last two are optimized out
    auto const debug = compiler.value().disassemble(part_as_program(full.value().dxil, "ILDB"));
    REQUIRE(debug.has_value());
    auto const& t = debug.value();
    CHECK(t.contains("name: \"v\"")).dump("debug", t);
    CHECK(t.contains("!DIExpression(DW_OP_bit_piece, 0, 32)")).dump("debug", t);
    CHECK(t.contains("!DIExpression(DW_OP_bit_piece, 32, 32)")).dump("debug", t);
    CHECK(!t.contains("!DIExpression(DW_OP_bit_piece, 64, 32)")).dump("debug", t);
    CHECK(!t.contains("!DIExpression(DW_OP_bit_piece, 96, 32)")).dump("debug", t);
}

TEST("slib - SGL's DXIL at full states a narrowed struct's variables by the bits of the parts loaded, through a copy "
     "into another layout and a load narrowed again, and passes the validator (EMIT-267, EMIT-298)")
{
    auto compiler = ssc::dxc::compiler::create();
    if (compiler.has_error())
        SKIP("no DXC");
    // `outer` in a buffer strides its array by 4 bytes and pads `k`, so the load is copied into its value's layout
    constexpr cc::string_view source = "struct inner:\n"
                                       "    p: float3\n"
                                       "    q: float\n"
                                       "struct outer:\n"
                                       "    m: float4\n"
                                       "    n: inner\n"
                                       "    w: float[3]\n"
                                       "    k: uint2\n"
                                       "binding work:\n"
                                       "    outers: buffer[outer]\n"
                                       "    sink: mut buffer[float]\n"
                                       "    inners: mut buffer[inner]\n"
                                       "\n"
                                       "@compute(64) fun copied(@thread_id id: int3){work}:\n"
                                       "    let o = work.outers[id.x]\n"
                                       "    work.inners[id.x] = o.n\n"
                                       "    work.sink[id.x] = o.w[1] + float(o.k.y)\n"
                                       "\n"
                                       "@compute(64) fun again(@thread_id id: int3){work}:\n"
                                       "    let o = work.outers[id.x]\n"
                                       "    let w = o.w\n"
                                       "    work.sink[id.x] = w[1]\n";
    struct stated
    {
        cc::string_view entry;
        cc::vector<cc::string_view> pieces;
        cc::vector<cc::string_view> absent;
    };
    // `o`'s bits: m 0 to 127, n.p 128 to 223, n.q 224, w 256 to 351, k 352 to 415
    auto const cases = cc::vector<stated>{
        {"copied",
         {"var:\"o\" !DIExpression(DW_OP_bit_piece, 128, 32)", "var:\"o\" !DIExpression(DW_OP_bit_piece, 160, 32)",
          "var:\"o\" !DIExpression(DW_OP_bit_piece, 192, 32)", "var:\"o\" !DIExpression(DW_OP_bit_piece, 224, 32)",
          "var:\"o\" !DIExpression(DW_OP_bit_piece, 288, 32)", "var:\"o\" !DIExpression(DW_OP_bit_piece, 384, 32)"},
         {"var:\"o\" !DIExpression(DW_OP_bit_piece, 0, 32)", "var:\"o\" !DIExpression(DW_OP_bit_piece, 256, 32)",
          "var:\"o\" !DIExpression(DW_OP_bit_piece, 352, 32)"}},
        {"again",
         {"var:\"o\" !DIExpression(DW_OP_bit_piece, 288, 32)", "var:\"w\" !DIExpression(DW_OP_bit_piece, 32, 32)"},
         {"var:\"w\" !DIExpression(DW_OP_bit_piece, 0, 32)", "var:\"w\" !DIExpression(DW_OP_bit_piece, 64, 32)"}},
    };
    for (auto const& c : cases)
    {
        auto const request = [&](sgl::emit::debug_info level)
        {
            return sgl::compile_to_text({.source = source,
                                         .source_name = "parts.sgl",
                                         .entry_point = c.entry,
                                         .target = sgl::emit::target::hlsl_dx12,
                                         .native = sgl::emit::native_route::require,
                                         .native_debug_info = level});
        };
        auto const none = request(sgl::emit::debug_info::none);
        auto const full = request(sgl::emit::debug_info::full);
        REQUIRE(none.has_value()).dump("entry", c.entry);
        REQUIRE(full.has_value()).dump("entry", c.entry).dump("error", full.has_error() ? full.error() : cc::string());
        auto const refused = compiler.value().validate(full.value().dxil);
        CHECK(!refused.has_value()).dump("entry", c.entry).dump("validator", refused.value_or(cc::string()));

        auto const program = compiler.value().disassemble(part_as_program(full.value().dxil, "DXIL"));
        auto const without = compiler.value().disassemble(part_as_program(none.value().dxil, "DXIL"));
        REQUIRE(program.has_value());
        REQUIRE(without.has_value());
        CHECK(program.value() == without.value()).dump("entry", c.entry);

        auto const debug = compiler.value().disassemble(part_as_program(full.value().dxil, "ILDB"));
        REQUIRE(debug.has_value());
        for (auto const piece : c.pieces)
            CHECK(debug.value().contains(piece)).dump("entry", c.entry).dump("piece", piece).dump("debug", debug.value());
        for (auto const piece : c.absent)
            CHECK(!debug.value().contains(piece)).dump("entry", c.entry).dump("piece", piece).dump("debug", debug.value());
    }
}

TEST("slib - SGL's DXIL at full states the parts a narrowed load leaves out of a variable an earlier value described "
     "as undef, keeps the program and passes the validator (EMIT-267, EMIT-298)")
{
    auto compiler = ssc::dxc::compiler::create();
    if (compiler.has_error())
        SKIP("no DXC");
    // the first load reads `c` and `d` of `p`, the second `a` and `b`, so each leaves the others' values stale
    constexpr cc::string_view source = "struct four:\n"
                                       "    a: float\n"
                                       "    b: float\n"
                                       "    c: float\n"
                                       "    d: float\n"
                                       "binding work:\n"
                                       "    items: buffer[four]\n"
                                       "    sink: mut buffer[float]\n"
                                       "\n"
                                       "@compute(64) fun run(@thread_id id: int3){work}:\n"
                                       "    let mut p = work.items[id.x + 1]\n"
                                       "    work.sink[id.x] = p.c + p.d\n"
                                       "    p = work.items[id.x]\n"
                                       "    work.sink[id.x + 1] = p.a + p.b\n";
    auto const request = [&](sgl::emit::debug_info level)
    {
        return sgl::compile_to_text({.source = source,
                                     .source_name = "restated.sgl",
                                     .entry_point = "run",
                                     .target = sgl::emit::target::hlsl_dx12,
                                     .native = sgl::emit::native_route::require,
                                     .native_debug_info = level});
    };
    auto const none = request(sgl::emit::debug_info::none);
    auto const full = request(sgl::emit::debug_info::full);
    REQUIRE(none.has_value());
    REQUIRE(full.has_value()).dump("error", full.has_error() ? full.error() : cc::string());
    auto const refused = compiler.value().validate(full.value().dxil);
    CHECK(!refused.has_value()).dump("validator", refused.value_or(cc::string()));

    auto const program = compiler.value().disassemble(part_as_program(full.value().dxil, "DXIL"));
    auto const without = compiler.value().disassemble(part_as_program(none.value().dxil, "DXIL"));
    REQUIRE(program.has_value());
    REQUIRE(without.has_value());
    CHECK(program.value() == without.value());

    // each of `p`'s four floats is stated undefined once, after the load that leaves it out
    auto const debug = compiler.value().disassemble(part_as_program(full.value().dxil, "ILDB"));
    REQUIRE(debug.has_value());
    auto const& t = debug.value();
    constexpr auto undefined_value = cc::string_view("@llvm.dbg.value(metadata float undef, ");
    auto undefined = isize(0);
    for (auto at = t.find(undefined_value); at >= 0; at = t.find(undefined_value, at + 1))
        ++undefined;
    CHECK(undefined == 4).dump("debug", t);
    for (auto const bits : {0, 32, 64, 96})
    {
        auto const expression = cc::format("var:\"p\" !DIExpression(DW_OP_bit_piece, {}, 32)", bits);
        auto found = false;
        for (auto at = t.find(undefined_value); at >= 0 && !found; at = t.find(undefined_value, at + 1))
        {
            auto const end = t.find(cc::string_view("\n"), at);
            found = t.subview({.offset = at, .size = (end >= 0 ? end : t.size()) - at}).contains(expression);
        }
        CHECK(found).dump("bits", bits).dump("debug", t);
    }
}

TEST("slib - SGL's DXIL at full states a part undefined of a type the program computes nothing in, or nested in a "
     "struct or an array, keeps the program and passes the validator (EMIT-267)")
{
    auto compiler = ssc::dxc::compiler::create();
    if (compiler.has_error())
        SKIP("no DXC");
    struct described
    {
        cc::string_view name;
        cc::string_view source;
        /// How many leaves each `llvm.dbg.value` of an `undef` states: of `float`, of `i32` and of the case's own type.
        isize floats = 0;
        isize ints = 0;
        cc::string_view own = {};
        isize owns = 0;
    };
    // each first load or construct gives `p` a value the second leaves out a part of
    auto const cases = cc::vector<described>{
        {"half",
         "require shader_f16\n"
         "struct mixed:\n    a: float\n    h: half\n    d: float\n"
         "binding work:\n    items: buffer[mixed]\n    sink: mut buffer[float]\n"
         "@compute(64) fun run(@thread_id id: int3){work}:\n"
         "    let mut p = work.items[id.x + 1]\n    work.sink[id.x] = p.d\n"
         "    p = work.items[id.x]\n    work.sink[id.x + 1] = p.a\n",
         2, 0, "half undef", 2},
        {"double",
         "require shader_f64\n"
         "struct mixed:\n    a: float\n    w: double\n    d: float\n"
         "binding work:\n    items: buffer[mixed]\n    sink: mut buffer[float]\n"
         "@compute(64) fun run(@thread_id id: int3){work}:\n"
         "    let mut p = work.items[id.x + 1]\n    work.sink[id.x] = p.d\n"
         "    p = work.items[id.x]\n    work.sink[id.x + 1] = p.a\n",
         2, 0, "double undef", 2},
        {"nested",
         "struct inner:\n    x: float\n    y: uint\n"
         "struct outer:\n    a: float\n    i: inner\n    arr: float[3]\n"
         "binding work:\n    items: buffer[outer]\n    sink: mut buffer[float]\n"
         "@compute(64) fun run(@thread_id id: int3){work}:\n"
         "    let mut p = work.items[id.x + 1]\n    work.sink[id.x] = p.arr[1]\n"
         "    p = work.items[id.x]\n    work.sink[id.x + 1] = p.i.x\n",
         // the first states `a`, `i` and `arr`'s other two elements undefined, the second `a`, `i.y` and `arr`
         8, 2},
        {"bool",
         "struct flagged:\n    f: bool\n    x: float\n"
         "binding work:\n    sink: mut buffer[float]\n"
         "@compute(64) fun run(@thread_id id: int3){work}:\n"
         "    let mut p = flagged(f = work.sink[0] > 1.0, x = work.sink[1])\n"
         "    if p.f:\n        work.sink[2] = p.x\n"
         "    p = flagged(f = work.sink[3] > 1.0, x = work.sink[4] * 2.0)\n    work.sink[5] = p.x\n",
         0, 0, "i1 undef", 1},
    };
    for (auto const& c : cases)
    {
        auto const request = [&](sgl::emit::debug_info level)
        {
            return sgl::compile_to_text({.source = c.source,
                                         .source_name = "undefined.sgl",
                                         .entry_point = "run",
                                         .target = sgl::emit::target::hlsl_dx12,
                                         .native = sgl::emit::native_route::require,
                                         .native_debug_info = level});
        };
        auto const none = request(sgl::emit::debug_info::none);
        auto const full = request(sgl::emit::debug_info::full);
        REQUIRE(none.has_value()).dump("case", c.name);
        REQUIRE(full.has_value()).dump("case", c.name).dump("error", full.has_error() ? full.error() : cc::string());
        auto const refused = compiler.value().validate(full.value().dxil);
        CHECK(!refused.has_value()).dump("case", c.name).dump("validator", refused.value_or(cc::string()));

        auto const program = compiler.value().disassemble(part_as_program(full.value().dxil, "DXIL"));
        auto const without = compiler.value().disassemble(part_as_program(none.value().dxil, "DXIL"));
        REQUIRE(program.has_value());
        REQUIRE(without.has_value());
        CHECK(program.value() == without.value()).dump("case", c.name);

        auto const debug = compiler.value().disassemble(part_as_program(full.value().dxil, "ILDB"));
        REQUIRE(debug.has_value());
        auto const& t = debug.value();
        constexpr auto value_call = cc::string_view("@llvm.dbg.value(metadata ");
        auto floats = isize(0);
        auto ints = isize(0);
        auto owns = isize(0);
        auto others = isize(0);
        for (auto at = t.find(value_call); at >= 0; at = t.find(value_call, at + 1))
        {
            auto const from = at + value_call.size();
            auto const end = t.find(cc::string_view(","), from);
            auto const stated = t.subview({.offset = from, .size = end - from});
            if (!stated.ends_with(" undef"))
                continue;
            if (stated == "float undef")
                ++floats;
            else if (stated == "i32 undef")
                ++ints;
            else if (!c.own.empty() && stated == c.own)
                ++owns;
            else
                ++others;
        }
        CHECK(floats == c.floats).dump("case", c.name).dump("debug", t);
        CHECK(ints == c.ints).dump("case", c.name).dump("debug", t);
        CHECK(owns == c.owns).dump("case", c.name).dump("debug", t);
        CHECK(others == 0).dump("case", c.name).dump("debug", t);
    }
}

TEST("slib - SGL's DXIL at full states undefined a lane the DXIL module's cleanup removes from a variable an earlier "
     "value described, keeps the program and passes the validator (EMIT-267)")
{
    auto compiler = ssc::dxc::compiler::create();
    if (compiler.has_error())
        SKIP("no DXC");
    struct described
    {
        cc::string_view name;
        cc::string_view source;
        /// The bits each `llvm.dbg.value` of an `undef` of `scalar` states, `size` bits each, of a piece of `p` or `q`.
        cc::vector<int> undefined;
        cc::string_view scalar = "float";
        int size = 32;
        /// What the program computes `computed` times: the lanes left of it once the module removed the others.
        cc::string_view computes = "fmul";
        isize computed = 1;
    };
    // SGL's passes keep the product whole, since a lane of it is read; the DXIL module computes it lane by lane and
    // removes the lanes no one reads, `y` and `z`
    auto const cases = cc::vector<described>{
        {"var",
         "binding work:\n    sink: mut buffer[float]\n"
         "@compute(64) fun run(@thread_id id: int3){work}:\n"
         "    let mut p = float3(work.sink[0], work.sink[1], work.sink[2])\n"
         "    work.sink[3] = p.x + p.y + p.z\n"
         "    p = p * work.sink[4]\n"
         "    work.sink[5] = p.x\n",
         {32, 64}},
        // one statement states the same lanes each time it runs, so nothing stale can show
        {"let",
         "binding work:\n    sink: mut buffer[float]\n"
         "@compute(64) fun run(@thread_id id: int3){work}:\n"
         "    let p = float3(work.sink[0], work.sink[1], work.sink[2]) * work.sink[4]\n"
         "    work.sink[5] = p.x\n",
         {}},
        // the removed lane's own type, by the bits of its piece
        {"half",
         "require shader_f16\n"
         "binding work:\n    sink: mut buffer[float]\n"
         "@compute(64) fun run(@thread_id id: int3){work}:\n"
         "    let mut p = half3(work.sink[0] as half, work.sink[1] as half, work.sink[2] as half)\n"
         "    work.sink[3] = (p.x + p.y + p.z) as float\n"
         "    p = p * (work.sink[4] as half)\n"
         "    work.sink[5] = p.x as float\n",
         {16, 32},
         "half",
         16},
        {"double",
         "require shader_f64\n"
         "binding work:\n    sink: mut buffer[float]\n"
         "@compute(64) fun run(@thread_id id: int3){work}:\n"
         "    let mut p = double3(work.sink[0] as double, work.sink[1] as double, work.sink[2] as double)\n"
         "    work.sink[3] = (p.x + p.y + p.z) as float\n"
         "    p = p * (work.sink[4] as double)\n"
         "    work.sink[5] = p.x as float\n",
         {64, 128},
         "double",
         64},
        {"long",
         "require shader_int64\n"
         "binding work:\n    sink: mut buffer[int]\n"
         "@compute(64) fun run(@thread_id id: int3){work}:\n"
         "    let mut p = long3(work.sink[0] as long, work.sink[1] as long, work.sink[2] as long)\n"
         "    work.sink[3] = (p.x + p.y + p.z) as int\n"
         "    p = p * (work.sink[4] as long)\n"
         "    work.sink[5] = p.x as int\n",
         {64, 128},
         "i64",
         64,
         "mul nsw i64",
         1},
        // a bool is an `i1` in the program and a word in the variable, as HLSL stores one
        {"bool",
         "binding work:\n    sink: mut buffer[float]\n"
         "@compute(64) fun run(@thread_id id: int3){work}:\n"
         "    let v = float3(work.sink[0], work.sink[1], work.sink[2])\n"
         "    let mut p = v > float3(1.0)\n"
         "    if p.x and p.y and p.z:\n        work.sink[3] = 1.0\n"
         "    p = v > float3(work.sink[4])\n"
         "    if p.x:\n        work.sink[5] = 1.0\n",
         {32, 64},
         "i1",
         32,
         "fcmp",
         4},
        // a lane dead only since the lane that read it is: the module's sweep finds both, `q`'s product and `p`'s sum
        {"chain",
         "binding work:\n    sink: mut buffer[float]\n"
         "@compute(64) fun run(@thread_id id: int3){work}:\n"
         "    let mut q = float3(work.sink[0], work.sink[1], work.sink[2])\n"
         "    work.sink[3] = q.x + q.y + q.z\n"
         "    q = q * work.sink[4]\n"
         "    let p = q + float3(work.sink[6])\n"
         "    work.sink[5] = p.x\n",
         {32, 64}},
    };
    for (auto const& c : cases)
    {
        auto const request = [&](sgl::emit::debug_info level)
        {
            return sgl::compile_to_text({.source = c.source,
                                         .source_name = "cleaned.sgl",
                                         .entry_point = "run",
                                         .target = sgl::emit::target::hlsl_dx12,
                                         .native = sgl::emit::native_route::require,
                                         .native_debug_info = level});
        };
        auto const none = request(sgl::emit::debug_info::none);
        auto const full = request(sgl::emit::debug_info::full);
        REQUIRE(none.has_value()).dump("case", c.name);
        REQUIRE(full.has_value()).dump("case", c.name).dump("error", full.has_error() ? full.error() : cc::string());
        auto const refused = compiler.value().validate(full.value().dxil);
        CHECK(!refused.has_value()).dump("case", c.name).dump("validator", refused.value_or(cc::string()));

        auto const program = compiler.value().disassemble(part_as_program(full.value().dxil, "DXIL"));
        auto const without = compiler.value().disassemble(part_as_program(none.value().dxil, "DXIL"));
        REQUIRE(program.has_value());
        REQUIRE(without.has_value());
        CHECK(program.value() == without.value()).dump("case", c.name);
        // the product is computed for `x` alone, so the module did remove the other lanes
        auto computed = isize(0);
        for (auto at = program.value().find(c.computes); at >= 0; at = program.value().find(c.computes, at + 1))
            ++computed;
        CHECK(computed == c.computed).dump("case", c.name).dump("program", program.value());

        auto const debug = compiler.value().disassemble(part_as_program(full.value().dxil, "ILDB"));
        REQUIRE(debug.has_value());
        auto const& t = debug.value();
        auto const undefined_value = cc::format("@llvm.dbg.value(metadata {} undef, ", c.scalar);
        auto undefined = isize(0);
        for (auto at = t.find(undefined_value); at >= 0; at = t.find(undefined_value, at + 1))
            ++undefined;
        // and no other `undef` is stated
        constexpr auto any_value = cc::string_view(" undef, i64 0, metadata ");
        auto any_undefined = isize(0);
        for (auto at = t.find(any_value); at >= 0; at = t.find(any_value, at + 1))
            ++any_undefined;
        CHECK(undefined == c.undefined.size()).dump("case", c.name).dump("debug", t);
        CHECK(any_undefined == c.undefined.size()).dump("case", c.name).dump("debug", t);
        for (auto const bits : c.undefined)
        {
            auto const expression = cc::format("!DIExpression(DW_OP_bit_piece, {}, {})", bits, c.size);
            auto found = false;
            for (auto at = t.find(undefined_value); at >= 0 && !found; at = t.find(undefined_value, at + 1))
            {
                auto const end = t.find(cc::string_view("\n"), at);
                found = t.subview({.offset = at, .size = (end >= 0 ? end : t.size()) - at}).contains(expression);
            }
            CHECK(found).dump("case", c.name).dump("bits", bits).dump("debug", t);
        }
    }
}

TEST("slib - SGL's DXIL at full names each inlined parameter, a split struct's fields and a vector's file (EMIT-267)")
{
    auto compiler = ssc::dxc::compiler::create();
    if (compiler.has_error())
        SKIP("no DXC");
    // `x` is written at its one read, `s` reads the caller's local and `k` is a literal: none has a let of its own
    auto const parameters = sgl::compile_to_text({.source = "binding work:\n"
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
                                                            "    work.values[id.x] = total + scaled(start, 3.0)\n",
                                                  .source_name = "parameters.sgl",
                                                  .entry_point = "cs",
                                                  .target = sgl::emit::target::hlsl_dx12,
                                                  .native = sgl::emit::native_route::require,
                                                  .native_debug_info = sgl::emit::debug_info::full});
    REQUIRE(parameters.has_value()).dump("error", parameters.has_error() ? parameters.error() : cc::string());
    auto const refused = compiler.value().validate(parameters.value().dxil);
    CHECK(!refused.has_value()).dump("validator", refused.value_or(cc::string()));
    auto const text = compiler.value().disassemble(part_as_program(parameters.value().dxil, "ILDB"));
    REQUIRE(text.has_value()).dump("error", text.has_error() ? text.error().to_string() : cc::string());
    auto const& t = text.value();
    for (auto const name : {"x", "s", "k", "doubled", "r", "start", "total", "step"})
        CHECK(t.contains(cc::format("!DILocalVariable(tag: DW_TAG_auto_variable, name: \"{}\"", name))).context(name);
    CHECK(t.contains("!DILocalVariable(tag: DW_TAG_arg_variable, name: \"id\""));
    // LLVM's verifier, which D3D12's debug layer runs, asks a file of every class type: `id`'s int3 is one
    auto classes = 0;
    for (auto at = t.find("DW_TAG_class_type"); at >= 0; at = t.find("DW_TAG_class_type", at + 1))
    {
        auto const end = t.find('\n', at);
        auto const line = cc::string_view(t).subview({.offset = at, .size = (end < 0 ? t.size() : end) - at});
        CHECK(line.contains("file: !")).dump("type", line);
        ++classes;
    }
    CHECK(classes > 0);

    // a struct split into its fields, whose array an unrolled loop indexes, compiles and states each field
    auto const unrolled
        = sgl::compile_to_text({.source = "struct Boxes:\n"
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
                                          "    let b = Boxes(matrices = work.matrices, active = work.active)\n"
                                          "    let p = float3(id.x as float, 0.0, 0.0)\n"
                                          "    work.values[id.x] = if clipped(b, p) => 1.0 else 0.0\n",
                                .source_name = "unrolled.sgl",
                                .entry_point = "cs",
                                .target = sgl::emit::target::hlsl_dx12,
                                .native = sgl::emit::native_route::require,
                                .native_debug_info = sgl::emit::debug_info::full});
    REQUIRE(unrolled.has_value()).dump("error", unrolled.has_error() ? unrolled.error() : cc::string());
    CHECK(!compiler.value().validate(unrolled.value().dxil).has_value());
    auto const fields = compiler.value().disassemble(part_as_program(unrolled.value().dxil, "ILDB"));
    REQUIRE(fields.has_value());
    CHECK(fields.value().contains("name: \"b\""));
    CHECK(fields.value().contains("name: \"Boxes\""));
}

TEST("slib - SGL's DXIL places a candidate loop of an inlined function in that function, inlined at its call "
     "(EMIT-257)")
{
    auto compiler = ssc::dxc::compiler::create();
    if (compiler.has_error())
        SKIP("no DXC");
    // the prelude's `while` that steps the candidates is lowered after its body, the loop's, which stands in
    // open_above's frame: the `while` keeps its own chain of calls, open_above's line 12 called at line 18
    auto const source = "require ray_query\n"                                                            // 1
                        "\n"                                                                             // 2
                        "binding traced:\n"                                                              // 3
                        "    world: acceleration_structure[.triangles]\n"                                // 4
                        "    hits: mut buffer[uint]\n"                                                   // 5
                        "\n"                                                                             // 6
                        "fun open_above(x: float){traced} -> bool:\n"                                    // 7
                        "    if x < 0.0:\n"                                                              // 8
                        "        return false\n"                                                         // 9
                        "    let r = ray(origin = pos3(x, 0.0, 0.0), direction = vec3(0.0, 1.0, 0.0))\n" // 10
                        "    let q = traced.world.query(r)\n"                                            // 11
                        "    for c in q.candidates:\n"                                                   // 12
                        "        continue\n"                                                             // 13
                        "    return q.hit.t > 1.0\n"                                                     // 14
                        "\n"                                                                             // 15
                        "@compute(64) fun cs(@thread_id id: int3){traced}:\n"                            // 16
                        "    if id.x == 0:\n"                                                            // 17
                        "        traced.hits[0] = if open_above(id.y as float) => 1u else 0u\n"          // 18
                        "    traced.hits[id.x] = traced.hits[id.x] + 1u\n";                              // 19
    for (auto const level : {sgl::emit::debug_info::lines, sgl::emit::debug_info::full})
    {
        auto const t = debug_module_of(compiler.value(), source, "cs", level);
        CHECK(scope_problems(t).empty()).dump("problems", scope_problems(t)).dump("debug", t);
        // the step itself, at the loop's line
        auto const step = t.find("@dx.op.rayQuery_Proceed.i1(i32 180");
        REQUIRE(step >= 0);
        auto const end = t.find('\n', step);
        CHECK(cc::string_view(t).subview(cc::start_end{step, end}).contains("; line:12")).dump("debug", t);
    }
}

TEST("slib - SGL's DXIL places an `if` whose arm ends in an inlined call at its own line, in its own function "
     "(EMIT-181)")
{
    auto compiler = ssc::dxc::compiler::create();
    if (compiler.has_error())
        SKIP("no DXC");
    // the `if` at line 10 is rebuilt after its arm, whose last statement is leaf's line 6 inlined at line 12: it keeps
    // its own chain of calls, none, and never leaf's, which would place line 10 in leaf inlined at line 12
    auto const source = "binding work:\n"                                  // 1
                        "    values: mut buffer[float]\n"                  // 2
                        "\n"                                               // 3
                        "fun leaf(c: mut float, by: float):\n"             // 4
                        "    let d = c * by\n"                             // 5
                        "    c = d + 1.0\n"                                // 6
                        "\n"                                               // 7
                        "@compute(1) fun cs(@thread_id id: int3){work}:\n" // 8
                        "    let mut total = work.values[0]\n"             // 9
                        "    if total > 0.0:\n"                            // 10
                        "        work.values[3] = total\n"                 // 11
                        "        leaf(mut total, work.values[1])\n"        // 12
                        "    work.values[2] = total\n";                    // 13
    for (auto const level : {sgl::emit::debug_info::lines, sgl::emit::debug_info::full})
    {
        auto const t = debug_module_of(compiler.value(), source, "cs", level);
        CHECK(scope_problems(t).empty()).dump("problems", scope_problems(t)).dump("debug", t);
        auto at_if = isize(0);
        auto inlined_at_if = cc::vector<cc::string>();
        for (auto at = t.find("!DILocation(line: 10, "); at >= 0; at = t.find("!DILocation(line: 10, ", at + 1))
        {
            auto end = t.find('\n', at);
            if (end < 0)
                end = t.size();
            auto const node = cc::string_view(t).subview(cc::start_end{at, end});
            ++at_if;
            if (node.contains("inlinedAt:"))
                inlined_at_if.push_back(cc::string(node));
        }
        CHECK(at_if > 0).dump("debug", t);
        CHECK(inlined_at_if.empty()).dump("locations", inlined_at_if).dump("debug", t);
    }
}

TEST("slib - SGL's DXIL states a caller's variable an inlined function writes at the call, in the caller's subprogram "
     "(EMIT-267)")
{
    auto compiler = ssc::dxc::compiler::create();
    if (compiler.has_error())
        SKIP("no DXC");
    // `total` is cs's, and its new value is computed in bump's body: it is stated at line 9, the call
    auto const once = "binding work:\n"                                  // 1
                      "    values: mut buffer[float]\n"                  // 2
                      "\n"                                               // 3
                      "fun bump(c: mut float, by: float):\n"             // 4
                      "    c = c + by\n"                                 // 5
                      "\n"                                               // 6
                      "@compute(1) fun cs(@thread_id id: int3){work}:\n" // 7
                      "    let mut total = work.values[0]\n"             // 8
                      "    bump(mut total, work.values[1])\n"            // 9
                      "    work.values[2] = total\n";                    // 10
    auto const t = debug_module_of(compiler.value(), once, "cs", sgl::emit::debug_info::full);
    CHECK(scope_problems(t).empty()).dump("problems", scope_problems(t)).dump("debug", t);
    // stated at line 8, where it is declared, then at line 9, the call: never at bump's line 5
    auto const total = lines_stating(t, "total");
    CHECK(total.size() >= 2).dump("debug", t);
    CHECK(holds(total, 9)).dump("lines", total).dump("debug", t);
    CHECK(!holds(total, 5)).dump("lines", total).dump("debug", t);

    // two deep: `acc` is middle's, written in inner's body, so it stands at middle's call of inner, inlined at cs's
    auto const nested = "binding work:\n"                                  // 1
                        "    values: mut buffer[float]\n"                  // 2
                        "\n"                                               // 3
                        "fun inner(c: mut float, by: float):\n"            // 4
                        "    c = c * by + 1.0\n"                           // 5
                        "\n"                                               // 6
                        "fun middle(x: float) -> float:\n"                 // 7
                        "    let mut acc = x\n"                            // 8
                        "    inner(mut acc, x)\n"                          // 9
                        "    inner(mut acc, 2.0)\n"                        // 10
                        "    return acc\n"                                 // 11
                        "\n"                                               // 12
                        "@compute(1) fun cs(@thread_id id: int3){work}:\n" // 13
                        "    let mut total = work.values[0]\n"             // 14
                        "    inner(mut total, 3.0)\n"                      // 15
                        "    work.values[1] = middle(total)\n";            // 16
    auto const deep = debug_module_of(compiler.value(), nested, "cs", sgl::emit::debug_info::full);
    CHECK(scope_problems(deep).empty()).dump("problems", scope_problems(deep)).dump("debug", deep);
    // `acc` at middle's calls of inner, lines 9 and 10, and cs's `total` at cs's call, line 15: never at inner's line 5
    auto const acc = lines_stating(deep, "acc");
    CHECK(holds(acc, 10)).dump("lines", acc).dump("debug", deep);
    CHECK(!holds(acc, 5)).dump("lines", acc).dump("debug", deep);
    auto const outer = lines_stating(deep, "total");
    CHECK(holds(outer, 15)).dump("lines", outer).dump("debug", deep);
    CHECK(!holds(outer, 5)).dump("lines", outer).dump("debug", deep);
}

TEST("slib - SGL's DXIL names each subprogram's linkage by its name, an inlined function's and the raygen's alike")
{
    auto compiler = ssc::dxc::compiler::create();
    if (compiler.has_error())
        SKIP("no DXC");
    // NVIDIA's driver 621 ends the process on an inlined function's subprogram without a linkageName when the debug
    // layer is on (docs/bugs-external/nvidia-d3d12-inlined-function-debug-info-without-linkage-name-ends-process)
    auto const source = "require raytracing_pipeline\n"
                        "\n"
                        "binding scaled:\n"
                        "    values: mut buffer[float]\n"
                        "\n"
                        "fun scale(x: float) -> float:\n"
                        "    let y = x * 3.0\n"
                        "    if y > 100.0:\n"
                        "        return 100.0\n"
                        "    return y\n"
                        "\n"
                        "@raygen fun rg(@launch_id id: int3){scaled}:\n"
                        "    scaled.values[id.x] = scale(scaled.values[id.x])\n";
    for (auto const level : {sgl::emit::debug_info::lines, sgl::emit::debug_info::full})
    {
        auto const t = debug_module_of(compiler.value(), source, "rg", level);
        CHECK(scope_problems(t).empty()).dump("problems", scope_problems(t)).dump("debug", t);
        CHECK(t.contains("!DISubprogram(name: \"rg\", linkageName: \"rg\"")).dump("debug", t);
        CHECK(t.contains("!DISubprogram(name: \"scale\", linkageName: \"scale\"")).dump("debug", t);
    }
}

TEST("slib - SGL's DXIL places a pipeline stage's own lines in its function, and the prelude lines that make its "
     "parameter in their file (EMIT-257)")
{
    auto compiler = ssc::dxc::compiler::create();
    if (compiler.has_error())
        SKIP("no DXC");
    // the stage's body starts with the prelude's, which makes `b` and stands in no call: the stage is still the
    // entry point's subprogram, and the prelude's lines a file of it
    auto const source = "require raytracing_pipeline\n"                                                  // 1
                        "\n"                                                                             // 2
                        "struct sphere_attributes:\n"                                                    // 3
                        "    normal: vec3\n"                                                             // 4
                        "\n"                                                                             // 5
                        "@intersection fun sphere(b: procedural_box) -> report[sphere_attributes]:\n"    // 6
                        "    let o = float3(b.object_ray.origin.x, b.object_ray.origin.y, 0.0)\n"        // 7
                        "    let t = dot(o, o) + (b.primitive_index as float)\n"                         // 8
                        "    if t < 0.0 => return report.none()\n"                                       // 9
                        "    return report(t = t, attributes = sphere_attributes(vec3(o.x, o.y, t)))\n"; // 10
    for (auto const level : {sgl::emit::debug_info::lines, sgl::emit::debug_info::full})
    {
        auto const t = debug_module_of(compiler.value(), source, "sphere", level);
        CHECK(scope_problems(t).empty()).dump("problems", scope_problems(t)).dump("debug", t);
        // one subprogram is the stage's, and it names its function and the stage's file
        auto const first = t.find("!DISubprogram(name: \"sphere\"");
        REQUIRE(first >= 0);
        CHECK(t.find("!DISubprogram(name: \"sphere\"", first + 1) < 0).dump("debug", t);
        auto const end = t.find('\n', first);
        auto const stage = cc::string_view(t).subview(cc::start_end{first, end});
        CHECK(stage.contains("function: void ()* @sphere")).dump("debug", t);
        auto const file = referenced(stage, "file: !");
        CHECK(t.contains(cc::format("!{} = !DIFile(filename: \"scopes.sgl\"", file))).dump("debug", t);
        // the prelude's lines in their own file, inside the stage
        CHECK(t.contains("!DILexicalBlockFile(scope: !")).dump("debug", t);
    }
}

TEST("slib - every entry point SGL's DXIL lowers passes the validator with its line table")
{
    auto compiler = ssc::dxc::compiler::create();
    if (compiler.has_error())
        SKIP("no DXC");
    auto files = files_under(nx::source_path("libs/graphics/shaped-graphics/tests/shaders/sgl"));
    files.push_back_range(files_under(nx::source_path("libs/graphics/shaped-graphics/tests/shaders/sgl_mixed")));
    files.push_back_range(files_under(nx::source_path("libs/graphics/shaped-rendering/shaders")));
    REQUIRE(!files.empty());

    auto const stride = nx::is_thorough() ? 1 : 8;
    auto validated = 0;
    auto seen = 0;
    for (auto const& file : files)
    {
        auto const source = read_file(file);
        auto const all = sgl::compile_all_to_text({.source = source, .targets = {sgl::emit::target::hlsl_dx12}});
        if (all.has_error())
            continue;
        for (auto const& entry : all.value())
        {
            if (seen++ % stride != 0)
                continue;
            // the lines alone, and every variable beside them (EMIT-267)
            for (auto const level : {sgl::emit::debug_info::lines, sgl::emit::debug_info::full})
            {
                auto const e = sgl::compile_to_text({.source = source,
                                                     .source_name = file,
                                                     .entry_point = entry.entry_point,
                                                     .target = sgl::emit::target::hlsl_dx12,
                                                     .native = sgl::emit::native_route::prefer,
                                                     .native_debug_info = level});
                if (e.has_error() || e.value().dxil.empty())
                    continue;
                ++validated;
                auto const refused = compiler.value().validate(e.value().dxil);
                CHECK(!refused.has_value())
                    .context(cc::format("{} {} at {}", file, entry.entry_point,
                                        level == sgl::emit::debug_info::full ? "full" : "lines"))
                    .dump("validator", refused.value_or(cc::string()));
                // LLVM's verifier, which D3D12's debug layer runs on the debug module, asks each location of an
                // inlined function its call, and every `llvm.dbg.*` a location in its variable's subprogram
                auto const text = compiler.value().disassemble(part_as_program(e.value().dxil, "ILDB"));
                REQUIRE(text.has_value());
                auto const& t = text.value();
                auto const problems = scope_problems(t);
                CHECK(problems.empty())
                    .context(cc::format("{} {} at {}", file, entry.entry_point,
                                        level == sgl::emit::debug_info::full ? "full" : "lines"))
                    .dump("problems", problems);
                if (level != sgl::emit::debug_info::full)
                    continue;
                for (auto at = t.find("call void @llvm.dbg."); at >= 0; at = t.find("call void @llvm.dbg.", at + 1))
                {
                    auto const end = t.find('\n', at);
                    auto const line = cc::string_view(t).subview({.offset = at, .size = (end < 0 ? t.size() : end) - at});
                    CHECK(line.contains("!dbg !")).context(cc::format("{} {}", file, entry.entry_point)).dump("call", line);
                }
            }
        }
    }
    CC_LOG_INFO("{} DXIL containers with a line table passed the validator", validated);
    CHECK(validated >= (nx::is_thorough() ? 200 : 20));
}
