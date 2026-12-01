// Times the first two BuildRaytracingAccelerationStructure calls of a process, on the system D3D12 runtime.
//
// Standalone: D3D12, DXGI and the C++ standard library, nothing else.
// The command list is recorded and closed, never executed: recording alone is what pays the compile.
//
//     repro.exe [<hex PCI vendor>]
//
// With a vendor, `1002` for AMD, it takes that vendor's first adapter instead of the high-performance one.
// Prints `device=<s> first=<s> second=<s>`, each the seconds of that call alone, then the adapter's name.
// Exit codes: 0 both builds were recorded, 2 setup failed.

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")

using Microsoft::WRL::ComPtr;

#define CHECK_HR(expr)                                                                   \
    do                                                                                   \
    {                                                                                    \
        if (HRESULT hr_ = (expr); FAILED(hr_))                                           \
        {                                                                                \
            std::printf("FAILED %s: 0x%08lx\n", #expr, static_cast<unsigned long>(hr_)); \
            return 2;                                                                    \
        }                                                                                \
    } while (false)

namespace
{
double seconds_since(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

ComPtr<ID3D12Resource> make_buffer(ID3D12Device* device, UINT64 size, D3D12_RESOURCE_STATES state)
{
    auto const heap = D3D12_HEAP_PROPERTIES{.Type = D3D12_HEAP_TYPE_DEFAULT};
    auto const desc = D3D12_RESOURCE_DESC{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                          .Width = size,
                                          .Height = 1,
                                          .DepthOrArraySize = 1,
                                          .MipLevels = 1,
                                          .SampleDesc = {.Count = 1},
                                          .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
                                          .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
    ComPtr<ID3D12Resource> buffer;
    device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&buffer));
    return buffer;
}
} // namespace

int main(int argc, char** argv)
{
    auto const vendor = argc > 1 ? static_cast<UINT>(std::strtoul(argv[1], nullptr, 16)) : 0u;
    ComPtr<IDXGIFactory6> factory;
    CHECK_HR(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
    // the first adapter, in high-performance order, of the vendor asked for that can trace rays
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<ID3D12Device5> device;
    auto device_s = 0.0;
    for (UINT i = 0; factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)) == S_OK; ++i)
    {
        auto desc = DXGI_ADAPTER_DESC1{};
        adapter->GetDesc1(&desc);
        auto const start = std::chrono::steady_clock::now();
        auto options5 = D3D12_FEATURE_DATA_D3D12_OPTIONS5{};
        if ((vendor == 0 || desc.VendorId == vendor)
            && SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_1, IID_PPV_ARGS(&device)))
            && SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options5, sizeof(options5)))
            && options5.RaytracingTier >= D3D12_RAYTRACING_TIER_1_0)
        {
            device_s = seconds_since(start);
            break;
        }
        device = nullptr;
    }
    if (!device)
    {
        std::printf("FAILED: no ray-tracing adapter of vendor %04x\n", vendor);
        return 2;
    }

    ComPtr<ID3D12CommandAllocator> allocator;
    CHECK_HR(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
    ComPtr<ID3D12GraphicsCommandList4> list;
    CHECK_HR(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)));

    // one triangle; its contents are never read, since the list never runs
    auto const vertices = make_buffer(device.Get(), 36, D3D12_RESOURCE_STATE_COMMON);
    auto geometry = D3D12_RAYTRACING_GEOMETRY_DESC{.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES,
                                                   .Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE};
    geometry.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
    geometry.Triangles.VertexCount = 3;
    geometry.Triangles.VertexBuffer = {.StartAddress = vertices->GetGPUVirtualAddress(), .StrideInBytes = 12};
    auto const inputs = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS{
        .Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL,
        .Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE,
        .NumDescs = 1,
        .DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY,
        .pGeometryDescs = &geometry};
    auto info = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO{};
    device->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &info);

    auto const result = make_buffer(device.Get(), info.ResultDataMaxSizeInBytes,
                                    D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
    auto const scratch = make_buffer(device.Get(), info.ScratchDataSizeInBytes, D3D12_RESOURCE_STATE_COMMON);
    if (!vertices || !result || !scratch)
    {
        std::printf("FAILED: buffer creation\n");
        return 2;
    }
    auto const build = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC{
        .DestAccelerationStructureData = result->GetGPUVirtualAddress(),
        .Inputs = inputs,
        .ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress()};

    auto start = std::chrono::steady_clock::now();
    list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    auto const first_s = seconds_since(start);

    start = std::chrono::steady_clock::now();
    list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    auto const second_s = seconds_since(start);
    CHECK_HR(list->Close());

    auto desc = DXGI_ADAPTER_DESC1{};
    adapter->GetDesc1(&desc);
    std::printf("device=%.3f first=%.3f second=%.3f\n", device_s, first_s, second_s);
    std::printf("adapter=%ls vendor=%04x\n", desc.Description, desc.VendorId);
    return 0;
}
