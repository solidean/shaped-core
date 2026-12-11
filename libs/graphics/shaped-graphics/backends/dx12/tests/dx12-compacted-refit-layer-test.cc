#include "dx12-test-common.hh"

#include <clean-core/common/utility.hh> // CC_DEFER
#include <clean-core/container/vector.hh>
#include <clean-core/string/format.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <clean-core/thread/atomic.hh>
#include <clean-core/thread/thread.hh>
#include <nexus/async-test.hh>
#include <nexus/test.hh>
#include <shaped-graphics/all.hh>
#include <shaped-graphics/backends/dx12/dx12_acceleration_structure.hh>
#include <shaped-graphics/backends/dx12/dx12_buffer.hh>
#include <shaped-graphics/backends/dx12/dx12_runtime.hh>
#include <shaped-graphics/context/impl/device_lifecycle.hh>
#include <shaped-graphics/raytracing/acceleration_structure.hh>

// Whether the D3D12 debug layer still reports the refit of a compacted BLAS as writing past its buffer.
// docs/bugs-external/d3d12-debug-layer-measures-compacted-refit-as-build is the bug and its reproduction.
//
// The defect is the layer's, whatever the adapter or its driver, so the runtime that brings the layer decides.
// The Agility SDK's layer is right, and compacted_refit_scope is never opened on it.
// Windows' own layer is wrong, and this test FAILS once an update mends it: that failure says the scope may go.

namespace
{
using namespace cc::primitive_defines;
namespace dx12 = sg::backend::dx12;

/// Enough for the compacted copy to be smaller than its source on every vendor; two are not on NVIDIA.
constexpr int triangle_count = 1000;

/// The build and revision of the first system layer measured to have the bug, 10.0.26100.10068.
/// The major and minor are left out: Windows answers 6.2 for them to an executable without a compatibility manifest.
constexpr auto first_measured_build = u32(26100);
constexpr auto first_measured_revision = u32(10068);

struct layer_version
{
    u32 major = 0;
    u32 minor = 0;
    u32 build = 0;
    u32 revision = 0;
};

/// The file version of the debug layer this process loaded, all zero where it has none.
layer_version loaded_layer_version()
{
    auto const module = GetModuleHandleW(L"d3d12SDKLayers.dll");
    wchar_t path[MAX_PATH] = {};
    if (module == nullptr || GetModuleFileNameW(module, path, MAX_PATH) == 0)
        return {};
    DWORD ignored = 0;
    auto data = cc::vector<byte>::create_defaulted(isize(GetFileVersionInfoSizeW(path, &ignored)));
    VS_FIXEDFILEINFO* fixed = nullptr;
    UINT size = 0;
    if (data.empty() || !GetFileVersionInfoW(path, 0, DWORD(data.size()), data.data())
        || !VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&fixed), &size) || fixed == nullptr)
        return {};
    return {.major = HIWORD(fixed->dwFileVersionMS),
            .minor = LOWORD(fixed->dwFileVersionMS),
            .build = HIWORD(fixed->dwFileVersionLS),
            .revision = LOWORD(fixed->dwFileVersionLS)};
}

/// Counts the reports of a structure written past its buffer that this thread provokes.
struct past_the_end_probe
{
    cc::atomic<int> reports = {0};
    cc::thread_id provoking_thread = cc::current_thread_id();

    void listen(dx12::dx12_context& ctx)
    {
        ctx.set_message_callback(
            [this](dx12::dx12_message_severity, cc::string_view message)
            {
                if (cc::current_thread_id() == provoking_thread
                    && message.contains("pDesc->DestAccelerationStructureData + SizeInBytes"))
                    reports.fetch_add(1, cc::memory_order_relaxed);
            });
    }

    [[nodiscard]] int take() { return reports.exchange(0, cc::memory_order_relaxed); }
};
} // namespace

ASYNC_TEST("sg dx12 - only the system's debug layer reports a compacted BLAS's refit as past its buffer")
{
    auto const ctx = dx12::make_fresh_context();
    if (ctx == nullptr)
        SKIP("no dx12 adapter");
    if (!ctx->supports_raytracing())
        SKIP("this adapter has no ray tracing");

    auto vertices = cc::vector<float>();
    for (auto i = 0; i < triangle_count; ++i)
    {
        auto const x = float(i % 32);
        auto const y = float(i / 32);
        for (auto const v : {x, y, 0.0f, x + 0.5f, y, 0.0f, x, y + 0.5f, 0.0f})
            vertices.push_back(v);
    }
    auto const input = ctx->persistent.create_buffer_from_data(vertices, sg::buffer_usage::accel_structure_build_input);
    auto const geometry = sg::blas_triangles{.vertices = input.raw(), .vertex_count = 3 * triangle_count};
    auto const flags = sg::accel_build_flag::allow_update | sg::accel_build_flag::allow_compaction;

    auto build = ctx->create_command_list();
    auto const source = build->raytracing.build_blas(cc::span<sg::blas_triangles const>(&geometry, 1), flags);
    REQUIRE(source != nullptr);
    ctx->submit_command_list(cc::move(build));
    co_await ctx->idle_completion();
    REQUIRE(source->compacted_size_in_bytes().has_value());

    auto compact = ctx->create_command_list();
    auto const copy = compact->raytracing.compact_blas(*source);
    REQUIRE(copy != nullptr);
    ctx->submit_command_list(cc::move(compact));
    co_await ctx->idle_completion();
    if (copy->size_in_bytes() >= source->size_in_bytes())
        SKIP("compaction saves nothing here, so the copy has a build's size");

    // Raw D3D12 from here: sg's own refit opens compacted_refit_scope, which would hide what this asks about.
    auto const copy_storage = std::dynamic_pointer_cast<dx12::dx12_blas const>(copy)->_dx12_storage;
    auto const vertex_storage = std::dynamic_pointer_cast<dx12::dx12_buffer const>(input.raw());
    REQUIRE(vertex_storage != nullptr);
    auto const scratch = std::dynamic_pointer_cast<dx12::dx12_buffer const>(ctx->persistent.create_raw_buffer(
        cc::max(source->build_scratch_size_in_bytes(), source->update_scratch_size_in_bytes()),
        sg::buffer_usage::readwrite_buffer));
    REQUIRE(scratch != nullptr);

    auto triangles = D3D12_RAYTRACING_GEOMETRY_DESC{};
    triangles.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
    triangles.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
    triangles.Triangles.VertexBuffer = {vertex_storage->gpu_virtual_address(), 3 * sizeof(float)};
    triangles.Triangles.VertexCount = UINT(3 * triangle_count);
    triangles.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
    auto fresh = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC{};
    fresh.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    fresh.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    fresh.Inputs.NumDescs = 1;
    fresh.Inputs.pGeometryDescs = &triangles;
    fresh.Inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE
                       | D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION;
    fresh.DestAccelerationStructureData = copy_storage->gpu_virtual_address();
    fresh.ScratchAccelerationStructureData = scratch->gpu_virtual_address();
    auto refit = fresh;
    refit.Inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
    refit.SourceAccelerationStructureData = copy_storage->gpu_virtual_address();

    dx12::ComPtr<ID3D12CommandAllocator> allocator;
    REQUIRE(SUCCEEDED(ctx->_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))));
    dx12::ComPtr<ID3D12GraphicsCommandList4> list;
    REQUIRE(SUCCEEDED(ctx->_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                                                      IID_PPV_ARGS(&list))));

    // Another context on this device logs the reports where it is the oldest without a listener.
    nx::allow_errors("pDesc->DestAccelerationStructureData + SizeInBytes", "sg.dx12");
    auto probe = past_the_end_probe();
    probe.listen(*ctx);
    CC_DEFER
    {
        ctx->set_message_callback({});
    };

    // The layer reports while recording, and the list is dropped unsubmitted, so the GPU never runs the control's overrun.
    auto refit_reports = 0;
    auto fresh_reports = 0;
    {
        sg::impl::raytracing_driver_hold const driver_guard;
        list->BuildRaytracingAccelerationStructure(&refit, 0, nullptr);
        refit_reports = probe.take();
        list->BuildRaytracingAccelerationStructure(&fresh, 0, nullptr);
        fresh_reports = probe.take();
    }
    (void)list->Close();

    if (fresh_reports == 0)
        SKIP("the debug layer is silent about a build that does not fit, so its silence on the refit says nothing");

    auto const layer = loaded_layer_version();
    auto const version = cc::format("{}.{}.{}.{}", layer.major, layer.minor, layer.build, layer.revision);
    if (dx12::runs_agility_runtime())
    {
        CHECK(refit_reports == 0)
            .context(cc::format("the Agility SDK's debug layer {} reports a compacted BLAS's refit again, as Windows' "
                                "does: "
                                "open compacted_refit_scope on it too (dx12_raytracing.cc)",
                                version));
        co_return;
    }

    auto const is_older_than_measured = layer.build < first_measured_build
                                     || (layer.build == first_measured_build && layer.revision < first_measured_revision);
    if (refit_reports == 0 && is_older_than_measured)
        SKIP(cc::format("the system's debug layer {} is older than any the bug was measured on", version));
    CHECK(refit_reports > 0)
        .context(cc::format("the system's debug layer {} no longer reports a compacted BLAS's refit, so Windows has "
                            "the fix: "
                            "remove compacted_refit_scope (dx12_debug_layer.hh), this test and "
                            "docs/bugs-external/d3d12-debug-layer-measures-compacted-refit-as-build",
                            version));
}
