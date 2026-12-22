#include <clean-core/string/string.hh>
#include <clean-core/string/string_view.hh>
#include <nexus/test.hh>
#include <shaped-graphics-language/driver/compile_to_text.hh>

using namespace cc::primitive_defines;

// docs/bugs-external/amd-d3d12-branching-nonuniform-loads-after-ray-query-hang: where the device reports
// `ray_query_load_workaround`, DXIL's flattening reads a load at a nonuniform index beside its branch after a ray query,
// and every other device keeps the branch as written.

namespace
{
struct dxil_compile
{
    isize branches = 0;
    bool consults = false;
};

[[nodiscard]] isize count_of(cc::string_view text, cc::string_view word)
{
    auto count = isize(0);
    for (auto at = isize(0); at + word.size() <= text.size(); ++at)
        if (text.subview({.offset = at, .size = word.size()}) == word)
            ++count;
    return count;
}

[[nodiscard]] dxil_compile dxil_for(cc::string_view source, bool workaround)
{
    auto device = sgl::check::feature_set();
    device.set(sgl::check::feature::ray_query);
    device.set(sgl::check::feature::binding_arrays);
    if (workaround)
        device.set(sgl::check::feature::ray_query_load_workaround);
    auto const e = sgl::compile_to_text({.source = source,
                                         .entry_point = "cs",
                                         .target = sgl::emit::target::hlsl_dx12,
                                         .device_features = device,
                                         .native = sgl::emit::native_route::require});
    REQUIRE(e.has_value()).dump("error", e.has_error() ? e.error() : cc::string());
    auto consults = false;
    for (auto const& axis : e.value().axes)
        consults = consults || axis.f == sgl::check::feature::ray_query_load_workaround;
    return {.branches = count_of(e.value().text, "branch_conditional"), .consults = consults};
}

/// After a trace where `traces`, `v` read by `read`: `slot` is a nonuniform index into the binding array `buffers`, and
/// `format` a word of its own beside it, as a mesh's format is.
[[nodiscard]] cc::string branching_loads(bool traces, cc::string_view read)
{
    auto source = cc::string("binding io:\n"
                             "    require binding_arrays\n"
                             "    require ray_query\n"
                             "    world: acceleration_structure[.triangles]\n"
                             "    buffers: bytes[64]\n"
                             "    slots: buffer[uint2]\n"
                             "    target: mut buffer[uint]\n"
                             "\n"
                             "@compute(64) fun cs(@thread_id id: int3){io}:\n"
                             "    let i = id.x as uint\n");
    source += traces
                ? "    let hit = io.world.trace(ray(origin = pos3(i as float, 1.0, 0.0), direction = vec3(0.0, -1.0, "
                  "0.0), t_min = 0.0, t_max = 10.0), c => hit_decision.accept)\n"
                  "    let is_hit = hit.is_hit\n"
                : "    let is_hit = i > 3u\n";
    source += "    let slot = io.slots[id.x].x\n"
              "    let format = io.slots[id.x].y\n";
    source += read;
    source += "    io.target[id.x] = if is_hit => v else 0u\n";
    return source;
}

/// A branch on the format around a load of the slot's buffer on each side, as a mesh's vertex reads branch.
constexpr auto k_on_format
    = cc::string_view("    let v = if format > 0u => io.buffers[nonuniform slot].load(i * 24u) else "
                      "io.buffers[nonuniform slot].load(i * 12u + 8u) >> 16u\n");
} // namespace

TEST("sgl ir ray query loads - under ray_query_load_workaround a nonuniform load leaves its branch after a trace")
{
    auto const source = branching_loads(true, k_on_format);
    auto const around = dxil_for(source, true);
    auto const plain = dxil_for(source, false);
    CHECK(around.branches < plain.branches);
    // whichever way it was written, the compile consulted the feature, so a shader cache keys by it
    CHECK(around.consults);
    CHECK(plain.consults);
}

TEST("sgl ir ray query loads - a program that traces nothing is written alike and consults nothing")
{
    auto const source = branching_loads(false, k_on_format);
    auto const around = dxil_for(source, true);
    auto const plain = dxil_for(source, false);
    CHECK(around.branches == plain.branches);
    CHECK(!around.consults);
    CHECK(!plain.consults);
}

TEST("sgl ir ray query loads - a load keeps a branch whose condition is computed from its element's index")
{
    // the branch may test that the element exists, and an element that does not is no buffer to read zeros of
    auto const source
        = branching_loads(true, "    let v = if slot + 1u < 64u => io.buffers[nonuniform slot].load(i * 4u) else 0u\n");
    auto const around = dxil_for(source, true);
    auto const plain = dxil_for(source, false);
    CHECK(around.branches > 0);
    CHECK(around.branches == plain.branches);
}
