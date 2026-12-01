// The BVH builder's warm-up: one throwaway BLAS build, recorded on a thread of its own and never executed.
// docs/bugs-external/intel-d3d12-first-acceleration-structure-build-compiles-per-executable is why.

#include <clean-core/common/log.hh>
#include <clean-core/common/profiling.hh>
#include <clean-core/common/time.hh>
#include <clean-core/platform/environment.hh>
#include <shaped-graphics/backends/dx12/dx12_context.hh>
#include <shaped-graphics/backends/dx12/dx12_runtime.hh>
#include <shaped-graphics/context/impl/device_lifecycle.hh>

namespace sg::backend::dx12
{
namespace
{
constexpr u32 k_intel_vendor_id = 0x8086;

[[nodiscard]] ComPtr<ID3D12Resource> create_warmup_buffer(ID3D12Device* device,
                                                          UINT64 size,
                                                          D3D12_RESOURCE_STATES state,
                                                          D3D12_RESOURCE_FLAGS flags)
{
    auto const heap = D3D12_HEAP_PROPERTIES{.Type = D3D12_HEAP_TYPE_DEFAULT};
    auto const desc = D3D12_RESOURCE_DESC{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                          .Width = size,
                                          .Height = 1,
                                          .DepthOrArraySize = 1,
                                          .MipLevels = 1,
                                          .SampleDesc = {.Count = 1},
                                          .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
                                          .Flags = flags};
    ComPtr<ID3D12Resource> buffer;
#if SG_HAS_AGILITY
    // A runtime that marks acceleration structures takes the mark only through the state-free creation call.
    if ((flags & D3D12_RESOURCE_FLAG_RAYTRACING_ACCELERATION_STRUCTURE) != 0)
    {
        ComPtr<ID3D12Device10> device10;
        auto const desc1 = D3D12_RESOURCE_DESC1{.Dimension = desc.Dimension,
                                                .Width = desc.Width,
                                                .Height = desc.Height,
                                                .DepthOrArraySize = desc.DepthOrArraySize,
                                                .MipLevels = desc.MipLevels,
                                                .SampleDesc = desc.SampleDesc,
                                                .Layout = desc.Layout,
                                                .Flags = desc.Flags};
        if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&device10))))
            device10->CreateCommittedResource3(&heap, D3D12_HEAP_FLAG_NONE, &desc1, D3D12_BARRIER_LAYOUT_UNDEFINED,
                                               nullptr, nullptr, 0, nullptr, IID_PPV_ARGS(&buffer));
        return buffer;
    }
#endif
    device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&buffer));
    return buffer;
}

/// Records one single-triangle BLAS build on a list of its own and releases everything unexecuted.
/// Every object is made on the device directly, so nothing of sg's resource tracking sees it.
void record_throwaway_build(ComPtr<ID3D12Device> const& device, bool marks_structures)
{
    CC_RECORD_SCOPE("sg.dx12.builder_warmup");
    auto const start = cc::current_time_steady_secs();

    ComPtr<ID3D12Device5> device5;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList4> list;
    if (FAILED(device.As(&device5))
        || FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)))
        || FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                                            IID_PPV_ARGS(&list))))
    {
        CC_LOG_DEBUG("the BVH builder's warm-up found no command list to record on; the first build pays the compile");
        return;
    }

    // the triangle's contents are never read, since the list never runs
    auto const vertices = create_warmup_buffer(device.Get(), 36, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_NONE);
    auto geometry = D3D12_RAYTRACING_GEOMETRY_DESC{.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES,
                                                   .Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE};
    geometry.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
    geometry.Triangles.VertexCount = 3;
    if (vertices != nullptr)
        geometry.Triangles.VertexBuffer = {.StartAddress = vertices->GetGPUVirtualAddress(), .StrideInBytes = 12};
    auto const inputs = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS{
        .Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL,
        .Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE,
        .NumDescs = 1,
        .DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY,
        .pGeometryDescs = &geometry};

    // the same hold every build of sg's takes, for NVIDIA's lifecycle deadlock; see device_lifecycle.hh
    sg::impl::raytracing_driver_hold const driver_guard;
    auto prebuild = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO{};
    device5->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &prebuild);

    auto result_flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
#if SG_HAS_AGILITY
    if (marks_structures)
        result_flags |= D3D12_RESOURCE_FLAG_RAYTRACING_ACCELERATION_STRUCTURE;
#else
    (void)marks_structures;
#endif
    auto const result = create_warmup_buffer(device.Get(), prebuild.ResultDataMaxSizeInBytes,
                                             D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, result_flags);
    auto const scratch = create_warmup_buffer(device.Get(), prebuild.ScratchDataSizeInBytes,
                                              D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    if (vertices == nullptr || result == nullptr || scratch == nullptr)
    {
        CC_LOG_DEBUG("the BVH builder's warm-up could not create its buffers; the first build pays the compile");
        list->Close();
        return;
    }

    auto const build = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC{
        .DestAccelerationStructureData = result->GetGPUVirtualAddress(),
        .Inputs = inputs,
        .ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress()};
    list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    list->Close();
    CC_LOG_DEBUG("the BVH builder's warm-up recorded its build in {:.3f} s", cc::current_time_steady_secs() - start);
}

/// What `SC_DX12_AS_WARMUP` asks of this process, where it asks anything.
[[nodiscard]] cc::optional<bool> builder_warmup_from_environment()
{
    auto const value = cc::environment_variable("SC_DX12_AS_WARMUP");
    if (!value.has_value())
        return {};
    if (value.value() == "on")
        return true;
    if (value.value() == "off")
        return false;
    CC_LOG_WARNING("SC_DX12_AS_WARMUP='{}' is ignored: the accepted values are 'on' and 'off'", value.value());
    return {};
}
} // namespace

void dx12_context::settle_builder_warmup(dx12_builder_warmup config)
{
    auto const& adapter = metrics.adapter();
    // Without threads, the warm-up would be the very stall it exists to move.
    if (!supports_raytracing() || adapter.is_software || !CC_HAS_THREADS)
        return;
    switch (config)
    {
    case dx12_builder_warmup::always:
        _builder_warmup_wanted = true;
        return;
    case dx12_builder_warmup::never:
        return;
    case dx12_builder_warmup::automatic:
        _builder_warmup_wanted = builder_warmup_from_environment().value_or(adapter.vendor_id == k_intel_vendor_id);
        return;
    }
}

void dx12_context::warm_up_builder()
{
    if (!_builder_warmup_wanted || _builder_warmup_started.exchange(true))
        return;
    auto device = _device;
    auto const marks_structures = marks_acceleration_structures();
    _builder_warmup.lock(
        [&](cc::native_thread& thread)
        {
            thread = cc::native_thread::start([device = cc::move(device), marks_structures]
                                              { record_throwaway_build(device, marks_structures); },
                                              {.name = "sg-bvh-warmup"});
        });
}

void dx12_context::join_builder_warmup()
{
    auto thread = _builder_warmup.lock([](cc::native_thread& t) { return cc::move(t); });
    if (thread.joinable())
        thread.join();
}
} // namespace sg::backend::dx12
