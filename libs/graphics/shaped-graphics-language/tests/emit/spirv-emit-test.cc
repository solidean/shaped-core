#include "emit-test-support.hh"

#include <clean-core/algorithm/sort.hh>
#include <clean-core/common/macros.hh>
#include <clean-core/platform/environment.hh>
#include <clean-core/platform/file_path.hh>
#include <clean-core/record/log.hh>
#include <clean-core/streams/file_stream.hh>
#include <clean-core/string/format.hh>
#include <clean-core/thread/async_parallel_for.hh>
#include <nexus/async-test.hh>
#include <nexus/source_root.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>

#include <cstdlib>
#include <filesystem>

using namespace cc::primitive_defines;

// SGL's own SPIR-V: what a module holds, and what `spirv-val` says of every compute entry point the fixtures hold.

namespace
{
constexpr cc::string_view k_doubled = "binding work:\n"
                                      "    values: mut buffer[float]\n"
                                      "\n"
                                      "@compute(64) fun run(@thread_id id: int3){work}:\n"
                                      "    work.values[id.x] = work.values[id.x] * 2.0 + 1.0\n";

constexpr cc::string_view k_precise = "binding work:\n"
                                      "    values: mut buffer[float]\n"
                                      "\n"
                                      "@float(.precise) @compute(64) fun run(@thread_id id: int3){work}:\n"
                                      "    work.values[id.x] = work.values[id.x] * 2.0 + 1.0\n";

constexpr cc::string_view k_rendered = "@vertex struct input:\n"
                                       "    at: float3\n"
                                       "\n"
                                       "@vertex fun run(v: input) -> hpos4 => hpos4(v.at.x, v.at.y, v.at.z, 1.0)\n";

[[nodiscard]] cc::result<sgl::emitted_source, cc::string> written(cc::string_view source,
                                                                  cc::string_view entry,
                                                                  sgl::emit::native_route route)
{
    return sgl::compile_to_text(
        {.source = source, .entry_point = entry, .target = sgl::emit::target::hlsl_vulkan, .native = route});
}

/// How many times the module decorates something with `decoration`, which takes no operands.
[[nodiscard]] isize decorated(cc::span<u32 const> words, u32 decoration)
{
    auto count = isize(0);
    for (auto at = isize(5); at < words.size(); at += isize(words[at] >> 16))
        if ((words[at] & 0xffffu) == 71 && words[at + 2] == decoration)
            ++count;
    return count;
}

/// How many instructions of `opcode` the module holds.
[[nodiscard]] isize counted(cc::span<u32 const> words, u32 opcode)
{
    auto count = isize(0);
    for (auto at = isize(5); at < words.size(); at += isize(words[at] >> 16))
        count += (words[at] & 0xffffu) == opcode ? 1 : 0;
    return count;
}

/// Whether the module states `capability`.
[[nodiscard]] bool has_capability(cc::span<u32 const> words, u32 capability)
{
    for (auto at = isize(5); at < words.size(); at += isize(words[at] >> 16))
        if ((words[at] & 0xffffu) == 17 && words[at + 1] == capability)
            return true;
    return false;
}

/// How many times the module states the execution mode `mode`.
[[nodiscard]] isize with_mode(cc::span<u32 const> words, u32 mode)
{
    auto count = isize(0);
    for (auto at = isize(5); at < words.size(); at += isize(words[at] >> 16))
        if ((words[at] & 0xffffu) == 16 && words[at + 2] == mode)
            ++count;
    return count;
}

constexpr cc::string_view k_pixel_surface
    = "require binding_arrays\n"
      "struct link:\n"
      "    @position position: hpos4\n"
      "    near: float2\n"
      "\n"
      "@pixel struct written:\n"
      "    color: float4\n"
      "    @depth(.greater_equal) depth: float\n"
      "    @sample_mask covered: uint\n"
      "\n"
      "@pixel fun surface_ps(l: link, @is_front_facing front: bool, @sample_mask seen: uint) -> written:\n"
      "    if not front => discard\n"
      "    return { color = float4(ddx(l.near.x), ddy(l.near.y), fwidth(l.near.x), 1.0), depth = 0.5, covered = seen "
      "}\n"
      "\n"
      "binding shelf:\n"
      "    images: texture_2d[float4][2]\n"
      "    smooth: sampler\n"
      "\n"
      "@pixel fun shelf_ps(l: link){shelf} -> float4:\n"
      "    let at = (l.position.x as int) % 2\n"
      "    return shelf.images[nonuniform at].sample(l.near, shelf.smooth)\n";

constexpr cc::string_view k_primitive_stages
    = "require geometry_shader\n"
      "require tessellation_shader\n"
      "struct point:\n"
      "    at: float2\n"
      "    frame: mat2\n"
      "\n"
      "struct factors:\n"
      "    @edge_factors edges: float[3]\n"
      "    @inside_factors inside: float\n"
      "    scale: float\n"
      "\n"
      "struct link:\n"
      "    @position position: hpos4\n"
      "\n"
      "@tessellation_control(partitioning = .integer, winding = .counter_clockwise)\n"
      "fun control(patch: point[3]) -> factors:\n"
      "    return { edges = [patch[0].at.x, 2.0, 3.0], inside = 4.0, scale = 1.0 }\n"
      "\n"
      "@tessellation_evaluation\n"
      "fun evaluate(patch: point[3], f: factors, @domain_location uvw: float3) -> link:\n"
      "    return { position = hpos4(uvw.x * patch[0].at.x, f.scale, f.edges[1], 1.0) }\n"
      "\n"
      "@geometry(max_vertices = 3)\n"
      "fun some(tri: link[3], stream: mut triangle_stream[link]):\n"
      "    for i in 0 ..< 3:\n"
      "        if tri[i].position.x > 0.0:\n"
      "            stream.emit(tri[i])\n"
      "    stream.end_strip()\n";

/// The name of every `.sgl` file under `root`, sorted, so a failure reads the same on every run.
[[nodiscard]] cc::vector<cc::string> files_under(cc::string_view root)
{
    namespace fs = std::filesystem;
    auto found = cc::vector<cc::string>();
    auto ec = std::error_code();
    for (auto const& e : fs::directory_iterator(fs::path(root.data(), root.data() + root.size()), ec))
        if (e.is_regular_file() && e.path().extension() == ".sgl")
            found.push_back(cc::string(e.path().generic_string().c_str()));
    cc::sort(found);
    return found;
}

[[nodiscard]] cc::string read_all(cc::string_view path)
{
    auto adapter = cc::file_read_stream_adapter::open(path);
    REQUIRE(adapter.has_value());
    auto stream = adapter.value().stream();
    auto bytes = stream.read_all();
    REQUIRE(bytes.has_value());
    return cc::string(cc::string_view(reinterpret_cast<char const*>(bytes.value().data()), bytes.value().size()));
}

void write_words(cc::string_view path, cc::span<u32 const> words)
{
    auto adapter = cc::file_write_stream_adapter::create(path);
    REQUIRE(adapter.has_value());
    auto stream = adapter.value().stream();
    REQUIRE(stream.write(words.as_bytes()).has_value());
    REQUIRE(stream.flush().has_value());
}

/// SPIR-V modules spirv-val reads in one process: each is a file in a directory of this process's own.
/// A process per module was most of the sweep's time, and on a loaded machine long enough for the watchdog.
/// A refused batch is validated again module by module, so a failure still names its file and entry point.
/// One batch belongs to one task: `add` is not safe to call from two threads at once.
class spirv_batch
{
public:
    spirv_batch() : _dir(cc::temp_file_path("sgl-spirv-batch"))
    {
        std::filesystem::create_directories(_dir.c_str_materialize());
    }
    spirv_batch(spirv_batch const&) = delete;
    spirv_batch& operator=(spirv_batch const&) = delete;
    ~spirv_batch()
    {
        auto ec = std::error_code();
        std::filesystem::remove_all(_dir.c_str_materialize(), ec);
    }

    void add(cc::span<u32 const> words, cc::string_view file, cc::string_view entry_point, cc::string_view with = "")
    {
        auto const path = cc::format("{}/{}.spv", _dir, _modules.size());
        write_words(path, words);
        _modules.push_back(
            {.path = path, .file = cc::string(file), .entry_point = cc::string(entry_point), .with = cc::string(with)});
    }

    void validate() const
    {
        if (_modules.empty() || run(_dir))
            return;
        for (auto const& m : _modules)
            CHECK(run(m.path)).dump("file", m.file).dump("entry", m.entry_point).dump("with", m.with);
    }

private:
    struct module
    {
        cc::string path;
        cc::string file;
        cc::string entry_point;
        cc::string with;
    };

    [[nodiscard]] static bool run(cc::string_view path)
    {
        auto command = cc::format("spirv-val --target-env vulkan1.3 --scalar-block-layout \"{}\"", path);
#if defined(CC_OS_EMSCRIPTEN) || defined(CC_OS_IOS) || defined(CC_OS_TVOS)
        (void)command;
        return true;
#else
        return std::system(command.c_str_materialize()) == 0;
#endif
    }

    cc::string _dir;
    cc::vector<module> _modules;
};
} // namespace

TEST("sgl spirv - a 16-bit normalized image is a storage image of its format, an extended one, which spirv-val takes")
{
#if defined(CC_OS_EMSCRIPTEN) || defined(CC_OS_IOS) || defined(CC_OS_TVOS)
    SKIP("this platform runs no spirv-val, and has no std::system to start one with");
#else
    struct norm16
    {
        cc::string_view name;
        u32 number; // SPIR-V's ImageFormat
        cc::string_view value;
    };
    constexpr norm16 formats[] = {
        {"r16_unorm", 14, "0.25"},
        {"r16_snorm", 19, "-0.25"},
        {"rg16_unorm", 12, "float2(0.25, 0.5)"},
        {"rg16_snorm", 17, "float2(-0.25, 0.5)"},
        {"rgba16_unorm", 10, "float4(0.25)"},
        {"rgba16_snorm", 16, "float4(-0.25)"},
    };
#if defined(CC_OS_WINDOWS)
    constexpr auto probe = "spirv-val --version > NUL 2>&1";
#else
    constexpr auto probe = "spirv-val --version > /dev/null 2>&1";
#endif
    auto const has_validator = std::system(probe) == 0;
    auto modules = spirv_batch();
    for (auto const& f : formats)
        for (auto const access : {"out", "mut"})
        {
            // a `mut` one reads the texel back too, which the format named in the type makes a typed load
            auto const source
                = cc::format("require extended_image_formats, readwrite_norm16_image_formats\n"
                             "\n"
                             "binding work:\n"
                             "    img: {} image_2d[.{}]\n"
                             "\n"
                             "@compute(8, 8) fun run(@thread_id id: int3){{work}}:\n"
                             "    work.img[id.xy] = {}\n"
                             "{}",
                             access, f.name, f.value,
                             cc::string_view(access) == "mut" ? "    work.img[id.xy] += work.img[id.xy]\n" : "");
            auto const e = written(source, "run", sgl::emit::native_route::require);
            REQUIRE(e.has_value());
            auto const& words = e.value().spirv;
            auto format = u32(0);
            auto extended = false;
            for (auto at = isize(5); at < words.size(); at += isize(words[at] >> 16))
            {
                if ((words[at] & 0xffffu) == 25) // OpTypeImage
                    format = words[at + 8];
                if ((words[at] & 0xffffu) == 17 && words[at + 1] == 49) // OpCapability StorageImageExtendedFormats
                    extended = true;
            }
            CHECK(format == f.number).dump("format", f.name).dump("access", access);
            CHECK(extended).dump("format", f.name).dump("access", access);
            modules.add(words, f.name, "run", access);
        }
    if (!has_validator)
        SKIP("no spirv-val on the path");
    modules.validate();
#endif
}

TEST("sgl spirv - a bgra8_unorm image, which SPIR-V names no format for, is Unknown, and DXIL compiles it too")
{
    // EMIT-98: a write states StorageImageWriteWithoutFormat and a read StorageImageReadWithoutFormat, as DXC's text
    // without `[[vk::image_format]]` does; once the lowering refused it and handed on no type, which aborted
    auto modules = spirv_batch();
    for (auto const access : {"out", "mut"})
    {
        auto const is_mut = cc::string_view(access) == "mut";
        auto const source = cc::format("require extended_image_formats{}\n"
                                       "\n"
                                       "binding work:\n"
                                       "    img: {} image_2d[.bgra8_unorm]\n"
                                       "\n"
                                       "@compute(4, 4) fun cs(@thread_id id: int3){{work}}:\n"
                                       "    work.img[id.xy] = float4(1.0)\n"
                                       "{}",
                                       is_mut ? ", readwrite_image_formats" : "", access,
                                       is_mut ? "    work.img[id.xy] += work.img[id.xy]\n" : "");
        auto const e = written(source, "cs", sgl::emit::native_route::require);
        REQUIRE(e.has_value()).dump("error", e.has_error() ? e.error() : cc::string());
        auto const& words = e.value().spirv;
        auto format = u32(99);
        auto reads = false;
        auto writes = false;
        for (auto at = isize(5); at < words.size(); at += isize(words[at] >> 16))
        {
            if ((words[at] & 0xffffu) == 25) // OpTypeImage
                format = words[at + 8];
            if ((words[at] & 0xffffu) == 17) // OpCapability
            {
                reads = reads || words[at + 1] == 55;
                writes = writes || words[at + 1] == 56;
            }
        }
        CHECK(format == 0).dump("access", access);
        CHECK(writes).dump("access", access);
        CHECK(reads == is_mut).dump("access", access);
        modules.add(words, "bgra8_unorm", "cs", access);

        auto const dxil = sgl::compile_to_text({.source = source,
                                                .entry_point = "cs",
                                                .target = sgl::emit::target::hlsl_dx12,
                                                .native = sgl::emit::native_route::require});
        REQUIRE(dxil.has_value()).dump("error", dxil.has_error() ? dxil.error() : cc::string());
        CHECK(!dxil.value().dxil.empty()).dump("access", access);
    }
#if !defined(CC_OS_EMSCRIPTEN) && !defined(CC_OS_IOS) && !defined(CC_OS_TVOS)
#if defined(CC_OS_WINDOWS)
    if (std::system("spirv-val --version > NUL 2>&1") != 0)
#else
    if (std::system("spirv-val --version > /dev/null 2>&1") != 0)
#endif
        SKIP("no spirv-val on the path");
    modules.validate();
#endif
}

TEST("sgl spirv - a module is SPIR-V 1.6, and states its workgroup")
{
    auto const e = written(k_doubled, "run", sgl::emit::native_route::require);
    REQUIRE(e.has_value());
    auto const& words = e.value().spirv;
    REQUIRE(words.size() > 5);
    CHECK(words[0] == 0x07230203u);
    CHECK(words[1] == 0x00010600u);
    // a reader of the program sees what the words were written from
    CHECK(e.value().text.contains("entry run [64 1 1]"));
    CHECK(e.value().text.contains("fmul"));
}

TEST("sgl spirv - an entry point's guarantee stands on each float operation it keeps (EMIT-185)")
{
    auto const fast = written(k_doubled, "run", sgl::emit::native_route::require);
    auto const precise = written(k_precise, "run", sgl::emit::native_route::require);
    REQUIRE(fast.has_value());
    REQUIRE(precise.has_value());
    CHECK(decorated(fast.value().spirv, 42) == 0);
    CHECK(decorated(precise.value().spirv, 42) == 2);

    // CHK-435: a request's float floor keeps them as if the entry point stated it
    auto const floored = sgl::compile_to_text({.source = k_doubled,
                                               .entry_point = "run",
                                               .target = sgl::emit::target::hlsl_vulkan,
                                               .float_floor = sgl::check::float_level::precise,
                                               .native = sgl::emit::native_route::require});
    REQUIRE(floored.has_value());
    CHECK(decorated(floored.value().spirv, 42) == 2);
}

TEST("sgl spirv - at .specials a float operation may contract, so it is undecorated, while its NaNs are kept "
     "(EMIT-233)")
{
    auto const at = [](sgl::check::float_level level)
    {
        auto const e = sgl::compile_to_text({.source = k_doubled,
                                             .entry_point = "run",
                                             .target = sgl::emit::target::hlsl_vulkan,
                                             .float_floor = level,
                                             .native = sgl::emit::native_route::require});
        REQUIRE(e.has_value()).dump("error", e.has_error() ? e.error() : cc::string());
        return e.value().spirv;
    };
    auto const specials = at(sgl::check::float_level::specials);
    auto const precise = at(sgl::check::float_level::precise);
    CHECK(decorated(specials, 42) == 0);
    CHECK(decorated(precise, 42) == 2);
    CHECK(with_mode(specials, 4461) == 1); // SignedZeroInfNanPreserve, for 32-bit floats
    CHECK(with_mode(precise, 4461) == 1);
}

namespace
{
/// A float's round trip through a half, at `level`.
[[nodiscard]] cc::string round_trip_at(cc::string_view level)
{
    return cc::format("require shader_f16\n"
                      "binding work:\n"
                      "    values: mut buffer[float]\n"
                      "\n"
                      "@float(.{}) @compute(64) fun run(@thread_id id: int3){{work}}:\n"
                      "    work.values[id.x] = (work.values[id.x] as half) as float\n",
                      level);
}

[[nodiscard]] sgl::emitted_source round_trip(cc::string_view level, bool folds, sgl::emit::native_route route)
{
    auto features = sgl::check::feature_set{sgl::check::feature::shader_f16, sgl::check::feature::float_specials};
    if (folds)
        features.set(sgl::check::feature::float_round_trip_workaround);
    auto const source = round_trip_at(level);
    auto e = sgl::compile_to_text({.source = source,
                                   .entry_point = "run",
                                   .target = sgl::emit::target::hlsl_vulkan,
                                   .device_features = features,
                                   .native = route});
    REQUIRE(e.has_value()).dump("error", e.has_error() ? e.error() : cc::string());
    return cc::move(e.value());
}
} // namespace

TEST("sgl spirv - at .precise a narrowing conversion is kept from a driver that folds its round trip (EMIT-282)")
{
    using sgl::emit::native_route;
    // NoContraction on the FMul of none: the conversion itself, where the device's driver folds the pair
    CHECK(decorated(round_trip("precise", true, native_route::require).spirv, 42) == 1);
    CHECK(decorated(round_trip("precise", false, native_route::require).spirv, 42) == 0);
    CHECK(decorated(round_trip("specials", true, native_route::require).spirv, 42) == 0);

    // the text: through f32tof16 on such a device alone, at a level that forbids the fold
    CHECK(round_trip("precise", true, native_route::text).text.contains("f16tof32(f32tof16("));
    CHECK(!round_trip("precise", false, native_route::text).text.contains("f32tof16"));
    CHECK(!round_trip("specials", true, native_route::text).text.contains("f32tof16"));

    // a bake keeps one variant for the devices whose driver folds it, at .precise alone
    auto const consults = [](sgl::emitted_source const& e)
    {
        for (auto const& a : e.axes)
            if (a.f == sgl::check::feature::float_round_trip_workaround)
                return true;
        return false;
    };
    CHECK(consults(round_trip("precise", false, native_route::text)));
    CHECK(!consults(round_trip("specials", false, native_route::text)));
}

TEST("sgl spirv - a pixel stage's position keeps its guarantee on the reciprocal it writes of w (EMIT-281)")
{
    // FragCoord's w is 1/w where the program reads w, so its one division is the program's own arithmetic
    constexpr cc::string_view source
        = "struct link:\n"
          "    @position position: hpos4\n"
          "\n"
          "@pixel fun loose_ps(l: link) -> float4 => float4(l.position.w)\n"
          "\n"
          "@float(.precise) @pixel fun strict_ps(l: link) -> float4 => float4(l.position.w)\n";
    auto const loose = written(source, "loose_ps", sgl::emit::native_route::require);
    auto const strict = written(source, "strict_ps", sgl::emit::native_route::require);
    REQUIRE(loose.has_value()).dump("error", loose.has_error() ? loose.error() : cc::string());
    REQUIRE(strict.has_value()).dump("error", strict.has_error() ? strict.error() : cc::string());
    CHECK(counted(loose.value().spirv, 136) == 1); // OpFDiv
    CHECK(counted(strict.value().spirv, 136) == 1);
    CHECK(decorated(loose.value().spirv, 42) == 0);
    CHECK(decorated(strict.value().spirv, 42) == 1);
}

namespace
{
/// A matrix product of a matrix product, a dot and a smoothstep, at `.fast` and at `.precise`.
constexpr cc::string_view k_products
    = "binding work:\n"
      "    values: mut buffer[float4]\n"
      "\n"
      "fun shaped(id: int3){work} -> float4:\n"
      "    let m = mat4(work.values[0], work.values[1], work.values[2], work.values[3])\n"
      "    let v = work.values[id.x]\n"
      "    let p = (m * m) * v\n"
      "    return p + float4(dot(v, p), smoothstep(v.x, v.y, v.z), 0.0, 0.0)\n"
      "\n"
      "@compute(64) fun loose(@thread_id id: int3){work}:\n"
      "    work.values[id.x] = shaped(id)\n"
      "\n"
      "@float(.precise) @compute(64) fun strict(@thread_id id: int3){work}:\n"
      "    work.values[id.x] = shaped(id)\n";

/// How many GLSL.std.450 instructions numbered `number` the module calls.
[[nodiscard]] isize extended(cc::span<u32 const> words, u32 number)
{
    auto count = isize(0);
    for (auto at = isize(5); at < words.size(); at += isize(words[at] >> 16))
        count += (words[at] & 0xffffu) == 12 && words[at + 4] == number ? 1 : 0;
    return count;
}
} // namespace

TEST("sgl spirv - at .precise a product is its scalar sums in the fixed order, and smoothstep DXC's grouping "
     "(EMIT-281)")
{
    auto const loose = written(k_products, "loose", sgl::emit::native_route::require);
    auto const strict = written(k_products, "strict", sgl::emit::native_route::require);
    REQUIRE(loose.has_value()).dump("error", loose.has_error() ? loose.error() : cc::string());
    REQUIRE(strict.has_value()).dump("error", strict.has_error() ? strict.error() : cc::string());
    auto const& fast = loose.value().spirv;
    auto const& precise = strict.value().spirv;

    // .fast keeps SPIR-V's own: OpDot, OpMatrixTimesVector, OpMatrixTimesMatrix and GLSL.std.450's SmoothStep
    CHECK(counted(fast, 148) == 1);
    CHECK(counted(fast, 145) == 1);
    CHECK(counted(fast, 146) == 1);
    CHECK(extended(fast, 49) == 1);

    // .precise leaves the order to no driver: 64 products of the matrices, 16 of the vector and 4 of the dot
    CHECK(counted(precise, 148) == 0);
    CHECK(counted(precise, 145) == 0);
    CHECK(counted(precise, 146) == 0);
    CHECK(counted(precise, 144) == 0); // nor OpVectorTimesMatrix
    CHECK(extended(precise, 49) == 0);
    CHECK(counted(precise, 133) >= 64 + 16 + 4 + 3); // OpFMul, smoothstep's three among them
    // and every float operation it writes is its own
    CHECK(decorated(precise, 42) >= counted(precise, 133) + counted(precise, 129));
}

TEST("sgl spirv - at .precise the geometry and mix are their fixed forms, and no extended instruction of them "
     "(EMIT-281)")
{
    constexpr cc::string_view source
        = "binding work:\n"
          "    values: mut buffer[float4]\n"
          "\n"
          "fun shaped(id: int3){work} -> float4:\n"
          "    let v = work.values[id.x]\n"
          "    let w = work.values[0]\n"
          "    let n = vec3(w.x, w.y, w.z)\n"
          "    let i = vec3(v.x, v.y, v.z)\n"
          "    let r = reflect(i, n) + refract(i, n, w.w) + cross(i, n)\n"
          "    let m = mix(v, w, v.x)\n"
          "    return m + normalize(v) + float4(r.x, r.y, r.z, length(v) + distance(v, w))\n"
          "\n"
          "@compute(64) fun loose(@thread_id id: int3){work}:\n"
          "    work.values[id.x] = shaped(id)\n"
          "\n"
          "@float(.precise) @compute(64) fun strict(@thread_id id: int3){work}:\n"
          "    work.values[id.x] = shaped(id)\n";
    auto const loose = written(source, "loose", sgl::emit::native_route::require);
    auto const strict = written(source, "strict", sgl::emit::native_route::require);
    REQUIRE(loose.has_value()).dump("error", loose.has_error() ? loose.error() : cc::string());
    REQUIRE(strict.has_value()).dump("error", strict.has_error() ? strict.error() : cc::string());
    auto const& fast = loose.value().spirv;
    auto const& precise = strict.value().spirv;

    // GLSL.std.450's FMix, Length, Distance, Cross, Normalize, Reflect and Refract, and InverseSqrt
    constexpr u32 own[] = {46, 66, 67, 68, 69, 71, 72, 32};
    auto at_fast = isize(0);
    for (auto const number : own)
    {
        at_fast += extended(fast, number);
        CHECK(extended(precise, number) == 0).dump("instruction", number);
    }
    CHECK(at_fast >= 7);
    // normalize divides 1 by the square root, which length, distance and refract take too
    CHECK(extended(precise, 31) >= 3);
    CHECK(counted(precise, 136) == 1); // OpFDiv
    CHECK(counted(precise, 148) == 0); // no OpDot
    CHECK(decorated(precise, 42)
          >= counted(precise, 133) + counted(precise, 129) + counted(precise, 131) + counted(precise, 142));
}

TEST("sgl spirv - a vector scaled by a scalar builds no splat, and an if around little is a select")
{
    auto const e = written("binding work:\n"
                           "    values: mut buffer[float4]\n"
                           "\n"
                           "@compute(64) fun run(@thread_id id: int3){work}:\n"
                           "    let s = work.values[0].w\n"
                           "    let mut v = work.values[id.x] * s\n"
                           "    if v.x > 1.0:\n"
                           "        v = v + float4(1.0, 2.0, 3.0, 4.0)\n"
                           "    work.values[id.x] = v\n",
                           "run", sgl::emit::native_route::require);
    REQUIRE(e.has_value());
    auto const& words = e.value().spirv;
    CHECK(counted(words, 142) == 1); // OpVectorTimesScalar
    CHECK(counted(words, 133) == 0); // no OpFMul of a splat
    CHECK(counted(words, 80) == 0);  // nor the OpCompositeConstruct it read
    CHECK(counted(words, 169) == 1); // OpSelect
    CHECK(counted(words, 245) == 0); // and no OpPhi
    CHECK(counted(words, 247) == 0); // nor the OpSelectionMerge it folded
}

TEST("sgl spirv - a splat a mix or a clamp reads too is written, though a scaling reads it without one")
{
#if defined(CC_OS_EMSCRIPTEN) || defined(CC_OS_IOS) || defined(CC_OS_TVOS)
    SKIP("this platform runs no spirv-val, and has no std::system to start one with");
#else
    // a mix's weight and a clamp's upper bound are each operation's third operand, the index that once stood for
    // "no splat" too, so the splat they shared with a scaling went unwritten (post/stack's cartoon and fade tint)
    constexpr cc::string_view source = "binding pass:\n"
                                       "    k: float4\n"
                                       "    v: float4\n"
                                       "\n"
                                       "struct link:\n"
                                       "    @position position: hpos4\n"
                                       "    uv: float2\n"
                                       "\n"
                                       "@pixel fun cartoon_ps(input: link){pass} -> float4:\n"
                                       "    let r = mix(pass.v.xyz, float3(1.0), pass.k.x)\n"
                                       "    let q = pass.v.xyz * pass.k.x\n"
                                       "    return float4(r.x + q.x, r.y, r.z, 1.0)\n"
                                       "\n"
                                       "@pixel fun fade_tint_ps(input: link){pass} -> float4:\n"
                                       "    let color = pass.v.xyz\n"
                                       "    let tinted = mix(float3(1.0), color, pass.k.y) * (color * pass.k.y)\n"
                                       "    return float4(tinted.x, tinted.y, tinted.z, 1.0)\n"
                                       "\n"
                                       "@pixel fun clamped_ps(input: link){pass} -> float4:\n"
                                       "    let c = clamp(pass.v.xyz, float3(0.0), float3(pass.k.z))\n"
                                       "    let s = c * pass.k.z\n"
                                       "    return float4(s.x, s.y, s.z, 1.0)\n"
                                       "\n"
                                       "@pixel fun chosen_ps(input: link){pass} -> float4:\n"
                                       "    let w = pass.k.w\n"
                                       "    let filled = float3(w)\n"
                                       "    let picked = if input.uv.x > 0.5 => pass.v.xyz else filled\n"
                                       "    let s = pass.v.xyz * w\n"
                                       "    let t = picked + s\n"
                                       "    return float4(t.x, t.y, t.z, 1.0)\n"
                                       "\n"
                                       "@pixel fun branched_ps(input: link){pass} -> float4:\n"
                                       "    let w = pass.k.w\n"
                                       "    let picked = if input.uv.x > 0.5 => pass.v else float4(w)\n"
                                       "    return picked * w\n";
#if defined(CC_OS_WINDOWS)
    constexpr auto probe = "spirv-val --version > NUL 2>&1";
#else
    constexpr auto probe = "spirv-val --version > /dev/null 2>&1";
#endif
    auto const has_validator = std::system(probe) == 0;
    auto modules = spirv_batch();
    // the splat is a choice's other arm, operand 2: of a vector select in chosen_ps, whose lanes are read together so
    // it is not split into scalar selects of the splat's scalar, and of a phi in branched_ps, whose arm loads
    for (auto const entry : {"cartoon_ps", "fade_tint_ps", "clamped_ps", "chosen_ps", "branched_ps"})
    {
        auto const e = written(source, entry, sgl::emit::native_route::require);
        REQUIRE(e.has_value());
        auto const& words = e.value().spirv;
        CHECK(counted(words, 142) == 1).dump("entry", entry); // the scaling is still OpVectorTimesScalar
        if (cc::string_view(entry) == "chosen_ps")
            CHECK(counted(words, 169) == 1); // one OpSelect of the whole vector
        if (cc::string_view(entry) == "branched_ps")
            CHECK(counted(words, 245) == 1); // one OpPhi of the whole vector
        modules.add(words, "splats", entry);
    }
    if (!has_validator)
        SKIP("no spirv-val on the path");
    modules.validate();
#endif
}

TEST("sgl spirv - a uniform sin and cos of one value in a loop are both written")
{
    // hoisting merged the two as one value, since it compared no math function (a lens flare's star step)
    auto const e = written("binding work:\n"
                           "    angle: float\n"
                           "    values: mut buffer[float2]\n"
                           "\n"
                           "@compute(64) fun run(@thread_id id: int3){work}:\n"
                           "    for i in 0 ..< id.x:\n"
                           "        let s = sin(work.angle)\n"
                           "        let c = cos(work.angle)\n"
                           "        work.values[i] = float2(s, c)\n",
                           "run", sgl::emit::native_route::require);
    REQUIRE(e.has_value());
    auto const& words = e.value().spirv;
    // OpExtInst of GLSL.std.450: result type, result, set, then the instruction, 13 Sin and 14 Cos
    auto sines = 0;
    auto cosines = 0;
    for (auto at = isize(5); at < words.size(); at += isize(words[at] >> 16))
        if ((words[at] & 0xffffu) == 12)
        {
            sines += words[at + 4] == 13 ? 1 : 0;
            cosines += words[at + 4] == 14 ? 1 : 0;
        }
    CHECK(sines == 1);
    CHECK(cosines == 1);
}

TEST("sgl spirv - a sample at a level takes its offset as ConstOffset beside Lod (EMIT-253)")
{
    auto const e
        = written("binding work:\n"
                  "    image: texture_2d[float4]\n"
                  "    image_array: texture_2d_array[float4]\n"
                  "    volume: texture_3d[float4]\n"
                  "    smooth: sampler\n"
                  "    results: mut buffer[float4]\n"
                  "\n"
                  "@compute(64) fun run(@thread_id id: int3){work}:\n"
                  "    let uv = float2(id.x as float, 0.5) / 64.0\n"
                  "    let a = work.image.sample(uv, work.smooth, level = 0.0, offset = int2(-1, 2))\n"
                  "    let b = work.image_array.sample(uv, work.smooth, layer = 1, level = 1.0, offset = int2(7, -8))\n"
                  "    let c = work.image.sample(uv, work.smooth, level = 2.0)\n"
                  "    let deep = float3(..uv, 0.5)\n"
                  "    let d = work.volume.sample(deep, work.smooth, level = 0.0, offset = int3(1, -1, 3))\n"
                  "    work.results[id.x] = a + b + c + d\n",
                  "run", sgl::emit::native_route::require);
    REQUIRE(e.has_value());
    auto const& words = e.value().spirv;
    // OpImageSampleExplicitLod: result type, result, sampled image, coordinate, then the image operands' mask
    auto masks = cc::vector<u32>();
    for (auto at = isize(5); at < words.size(); at += isize(words[at] >> 16))
        if ((words[at] & 0xffffu) == 88)
            masks.push_back(words[at + 5]);
    REQUIRE(masks.size() == 4);
    CHECK(masks[0] == 0xau); // Lod | ConstOffset
    CHECK(masks[1] == 0xau);
    CHECK(masks[2] == 0x2u); // Lod alone
    CHECK(masks[3] == 0xau); // a 3D texture's offset has three lanes
#if !defined(CC_OS_EMSCRIPTEN) && !defined(CC_OS_IOS) && !defined(CC_OS_TVOS)
#if defined(CC_OS_WINDOWS)
    constexpr auto probe = "spirv-val --version > NUL 2>&1";
#else
    constexpr auto probe = "spirv-val --version > /dev/null 2>&1";
#endif
    if (std::system(probe) != 0)
        SKIP("no spirv-val on the path");
    auto modules = spirv_batch();
    modules.add(words, "level offsets", "run");
    modules.validate();
#endif
}

TEST("sgl spirv - a pixel stage's surface is SPIR-V's own, and a discard goes on as a helper (EMIT-238)")
{
    auto const e = written(k_pixel_surface, "surface_ps", sgl::emit::native_route::require);
    REQUIRE(e.has_value());
    auto const& words = e.value().spirv;
    CHECK(counted(words, 5380) == 1); // OpDemoteToHelperInvocation
    CHECK(counted(words, 252) == 0);  // never OpKill, which would take the neighbour's derivatives with it
    // EVAL-144: coarse, where OpDPdx and its siblings would leave it to the implementation
    CHECK(counted(words, 213) == 1); // OpDPdxCoarse
    CHECK(counted(words, 214) == 1); // OpDPdyCoarse
    CHECK(counted(words, 215) == 1); // OpFwidthCoarse
    CHECK(counted(words, 207) + counted(words, 208) + counted(words, 209) == 0);
    CHECK(has_capability(words, 51)); // DerivativeControl
    CHECK(has_capability(words, 5379));
    CHECK(with_mode(words, 12) == 1); // DepthReplacing
    CHECK(with_mode(words, 14) == 1); // DepthGreater
    // `SampleMask` is an array of one, on both sides of the stage
    CHECK(counted(words, 65) >= 2);
}

TEST("sgl spirv - a nonuniform index reaches each value it decides (EMIT-239)")
{
    auto const e = written(k_pixel_surface, "shelf_ps", sgl::emit::native_route::require);
    REQUIRE(e.has_value());
    auto const& words = e.value().spirv;
    CHECK(has_capability(words, 5301));
    CHECK(has_capability(words, 5307));
    // the index, the chain, the load and the sampled image
    CHECK(decorated(words, 5300) == 4);
}

TEST("sgl spirv - what has no lowering yet is named, and a preference falls back to the text")
{
    auto const required = written(k_rendered, "run", sgl::emit::native_route::require);
    REQUIRE(required.has_error());
    CHECK(required.error().contains("which the SPIR-V route does not lower yet"));

    auto const preferred = written(k_rendered, "run", sgl::emit::native_route::prefer);
    REQUIRE(preferred.has_value());
    CHECK(preferred.value().spirv.empty());
    CHECK(preferred.value().native_gap.contains("no struct"));
    CHECK(!preferred.value().text.empty());
}

TEST("sgl spirv - a control stage hands each point on, waits for them all, then runs its body once per patch")
{
    auto const e = written(k_primitive_stages, "control", sgl::emit::native_route::require);
    REQUIRE(e.has_value());
    auto const words = cc::span<u32 const>(e.value().spirv);
    CHECK(has_capability(words, 3)); // Tessellation
    CHECK(!has_capability(words, 2));
    CHECK(counted(words, 224) == 1);  // OpControlBarrier
    CHECK(counted(words, 57) == 1);   // OpFunctionCall
    CHECK(counted(words, 54) == 2);   // OpFunction: the entry point and the body
    CHECK(with_mode(words, 22) == 1); // Triangles
    CHECK(with_mode(words, 4) == 1);  // VertexOrderCw: EMIT-134 mirrors the `.counter_clockwise` the source names
    CHECK(with_mode(words, 26) == 1); // OutputVertices
    CHECK(decorated(words, 15) == 3); // Patch: both factor arrays and `scale`
}

TEST("sgl spirv - an evaluation stage reads patch constants as inputs, and a geometry stage's emit stays in its branch")
{
    auto const evaluated = written(k_primitive_stages, "evaluate", sgl::emit::native_route::require);
    REQUIRE(evaluated.has_value());
    auto const read = cc::span<u32 const>(evaluated.value().spirv);
    CHECK(with_mode(read, 22) == 1);
    CHECK(with_mode(read, 26) == 0);
    CHECK(decorated(read, 15) == 3);

    auto const emitted = written(k_primitive_stages, "some", sgl::emit::native_route::require);
    REQUIRE(emitted.has_value());
    auto const stream = cc::span<u32 const>(emitted.value().spirv);
    CHECK(has_capability(stream, 2));  // Geometry
    CHECK(with_mode(stream, 29) == 1); // OutputTriangleStrip
    CHECK(counted(stream, 218) == 1);  // OpEmitVertex
    CHECK(counted(stream, 219) == 1);  // OpEndPrimitive
    CHECK(counted(stream, 247) >= 1);  // the branch around it: nothing lifts an effect out
}

TEST("sgl spirv - a patch's links take the locations after the control point's pieces")
{
    auto const e = written(k_primitive_stages, "control", sgl::emit::native_route::text);
    REQUIRE(e.has_value());
    // `at` at 0, `frame`'s two columns at 1 and 2
    CHECK(e.value().text.contains("[[vk::location(3)]] float scale"));
}

// A task per file, each handing its modules to spirv-val as one batch: the compiles run side by side, and the processes are few.
ASYNC_TEST("sgl spirv - every entry point of the fixtures that lowers is what spirv-val calls valid")
{
#if defined(CC_OS_EMSCRIPTEN) || defined(CC_OS_IOS) || defined(CC_OS_TVOS)
    SKIP("this platform runs no spirv-val, and has no std::system to start one with");
    co_return;
#else
    // dev.py puts the pinned Vulkan SDK's tools on the path
#if defined(CC_OS_WINDOWS)
    constexpr auto probe = "spirv-val --version > NUL 2>&1";
#else
    constexpr auto probe = "spirv-val --version > /dev/null 2>&1";
#endif
    if (std::system(probe) != 0)
        SKIP("no spirv-val on the path");

    auto files = files_under(nx::source_path(SGL_SG_SHADERS_DIR));
    files.push_back_range(files_under(cc::format("{}/../sgl_mixed", nx::source_path(SGL_SG_SHADERS_DIR))));
    files.push_back_range(files_under(nx::source_path(SGL_SR_SHADERS_DIR)));
    REQUIRE(!files.empty());

    struct lowered_counts
    {
        int compute = 0;
        int raster = 0;
        int primitive = 0;
        int mesh = 0;
        int ray = 0;
        int recording = 0;
        int guarded = 0;
    };
    auto counts = cc::vector<lowered_counts>::create_defaulted(files.size());
    co_await cc::async_parallel_for(
        files.size(),
        [&](isize file_index)
        {
            auto const& file = files[file_index];
            auto& n = counts[file_index];
            auto modules = spirv_batch();
            // every eighth module is sampled, counted from the file's index so a file of fewer still has its turn
            auto lined_modules = file_index;

            auto const source = read_all(file);
            // what names a module of another directory is the module tests', and this one reads a file alone
            auto const all = sgl::compile_all_to_text({.source = source, .targets = {sgl::emit::target::hlsl_vulkan}});
            if (all.has_error())
                return;
            for (auto const& entry : all.value())
            {
                auto const e = sgl::compile_to_text(
                    {.source = source,
                     .entry_point = entry.entry_point,
                     .target = sgl::emit::target::hlsl_vulkan,
                     .diagnostics = true,
                     .device_features = sgl::check::feature_set(sgl::check::feature::vertex_pipeline_stores),
                     .native = sgl::emit::native_route::prefer});
                if (e.has_error() || e.value().spirv.empty())
                    continue;
                auto const stage = e.value().stage;
                auto const is_raster = stage == sgl::check::stage::vertex || stage == sgl::check::stage::pixel;
                auto const is_primitive = stage == sgl::check::stage::geometry
                                       || stage == sgl::check::stage::tessellation_control
                                       || stage == sgl::check::stage::tessellation_evaluation;
                auto const is_mesh = stage == sgl::check::stage::mesh || stage == sgl::check::stage::task;
                auto const is_ray = stage >= sgl::check::stage::raygen;
                ++(is_ray ? n.ray : is_mesh ? n.mesh : is_primitive ? n.primitive : is_raster ? n.raster : n.compute);
                n.recording += e.value().debug_sites.empty() ? 0 : 1;
                modules.add(e.value().spirv, file, entry.entry_point);

                // EMIT-257 and EMIT-267: the line table and the variables are SPIR-V spirv-val takes too, every eighth
                // module, and each under --thorough
                if (nx::is_thorough() || lined_modules++ % 8 == 0)
                    for (auto const level : {sgl::emit::debug_info::lines, sgl::emit::debug_info::full})
                    {
                        auto const lined = sgl::compile_to_text(
                            {.source = source,
                             .source_name = file,
                             .entry_point = entry.entry_point,
                             .target = sgl::emit::target::hlsl_vulkan,
                             .diagnostics = true,
                             .device_features = sgl::check::feature_set(sgl::check::feature::vertex_pipeline_stores),
                             .native = sgl::emit::native_route::prefer,
                             .native_debug_info = level});
                        REQUIRE(lined.has_value());
                        modules.add(lined.value().spirv, file, entry.entry_point,
                                    level == sgl::emit::debug_info::full ? "its variables" : "its line table");
                    }

                // each profile, nothing here running what it guards; a report writes through the debug buffer
                for (auto const guard : {sgl::check::undefined_guard::abort, sgl::check::undefined_guard::report,
                                         sgl::check::undefined_guard::define})
                {
                    auto const profile = sgl::compile_to_text(
                        {.source = source,
                         .entry_point = entry.entry_point,
                         .target = sgl::emit::target::hlsl_vulkan,
                         .diagnostics = true,
                         .guards_undefined = guard,
                         .device_features = sgl::check::feature_set(sgl::check::feature::vertex_pipeline_stores),
                         .native = sgl::emit::native_route::prefer});
                    if (profile.has_error() || profile.value().spirv.empty())
                        continue;
                    ++n.guarded;
                    modules.add(profile.value().spirv, file, entry.entry_point,
                                cc::format("guard profile {}", int(guard)));
                }
            }
            modules.validate();
        },
        {.grain = 1});

    auto lowered = 0;
    auto raster_lowered = 0;
    auto primitive_lowered = 0;
    auto mesh_lowered = 0;
    auto ray_lowered = 0;
    auto recording = 0;
    auto guarded = 0;
    for (auto const& n : counts)
    {
        lowered += n.compute;
        raster_lowered += n.raster;
        primitive_lowered += n.primitive;
        mesh_lowered += n.mesh;
        ray_lowered += n.ray;
        recording += n.recording;
        guarded += n.guarded;
    }

    auto record_modules = spirv_batch();
    // what no fixture prints: every family a record holds, and a vertex stage's
    constexpr cc::string_view records
        = "require shader_f16\n"
          "enum tone:\n"
          "    low\n"
          "    high\n"
          "\n"
          "struct link:\n"
          "    @position position: hpos4\n"
          "\n"
          "@compute(4) fun records_cs(@thread_id id: int3):\n"
          "    print \"$(id.x) $(id.x as uint) $(id.x as float) $(half(0.5)) $(id.x > 1) $id $(tone.high)\"\n"
          "\n"
          "@vertex fun records_vs(@vertex_index v: int) -> link:\n"
          "    print \"vertex $v\"\n"
          "    return { position = hpos4(0.0, 0.0, 0.0, 1.0) }\n";
    for (auto const entry : {"records_cs", "records_vs"})
    {
        auto const e = sgl::compile_to_text(
            {.source = records,
             .entry_point = entry,
             .target = sgl::emit::target::hlsl_vulkan,
             .diagnostics = true,
             .device_features = sgl::check::feature_set(sgl::check::feature::vertex_pipeline_stores),
             .native = sgl::emit::native_route::require});
        REQUIRE(e.has_value());
        CHECK(e.value().debug_sites.size() == 1);
        record_modules.add(e.value().spirv, "records", entry);
    }
    record_modules.validate();

    // the numbers the slice reaches, so a lowering lost shows here rather than as a quiet fall back to DXC
    CC_LOG_INFO("SGL's SPIR-V lowers {} compute entry points, {} vertex and pixel ones, {} geometry and tessellation "
                "ones, and {} mesh and task ones",
                lowered, raster_lowered, primitive_lowered, mesh_lowered);
    CC_LOG_INFO("and {} ray-tracing ones", ray_lowered);
    CC_LOG_INFO("{} of them write debug records, and the robustness profiles lower {} entry points", recording, guarded);
    CHECK(lowered >= 120);
    CHECK(raster_lowered >= 82);
    CHECK(ray_lowered >= 48);
    CHECK(primitive_lowered >= 18);
    CHECK(recording >= 2);
    CHECK(guarded >= 880);
    CHECK(mesh_lowered >= 13);
#endif
}

TEST("sgl spirv - an any hit loads its payload and stores it back, though its body never reads it (EMIT-304)")
{
    // AMD's LLPC ignores a hit an any hit accepts where that any hit leaves a smaller payload than the pipeline's largest untouched
    constexpr cc::string_view source
        = "require raytracing_pipeline\n"
          "\n"
          "struct occlusion_payload:\n"
          "    is_open: bool\n"
          "\n"
          "rays probe_rays:\n"
          "    occlusion: occlusion_payload\n"
          "\n"
          "@any_hit fun ah(c: triangle_candidate, o: mut occlusion_payload) -> hit_decision:\n"
          "    return hit_decision.accept\n";
    auto const e = written(source, "ah", sgl::emit::native_route::require);
    REQUIRE(e.has_value()).dump("error", e.has_error() ? e.error() : cc::string());
    auto const& words = e.value().spirv;
    CHECK(counted(words, 61) == 1); // OpLoad
    CHECK(counted(words, 62) == 1); // OpStore
}
