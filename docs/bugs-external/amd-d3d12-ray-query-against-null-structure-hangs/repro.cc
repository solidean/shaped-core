// Inline ray queries against a null acceleration structure, on D3D12 alone.
//
//     repro.exe <shader.dxil> (--null | --stand-in) [--adapter <name part> | --adapter-index <i> | --warp]
//
// The shader is a compute entry point of 64 lanes reading `t0` as a RaytracingAccelerationStructure and writing a
// uint per lane to `u1`, a RWStructuredBuffer<uint>: 1 for a hit, 2 for a miss.
// `--null` binds an SRV whose location is 0, the null acceleration structure, which D3D12 defines as one every ray misses.
// `--stand-in` binds a TLAS holding one tiny triangle under instance mask 0, which no ray meets either.
// Every lane must store 2 either way.
//
// Exit codes: 0 every lane missed, 1 the device hung or was removed, 2 a lane stored something else,
// 3 no such adapter, 4 the setup failed.
// The line printed is `<result> | <adapter>, driver <version>`.

#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")

using Microsoft::WRL::ComPtr;

namespace
{
constexpr UINT groups = 16;
constexpr UINT lanes = groups * 64;

std::string adapter_label;

[[noreturn]] void fail(char const* what, HRESULT hr)
{
    std::printf("setup failed: %s (0x%08lX) | %s\n", what, static_cast<unsigned long>(hr), adapter_label.c_str());
    std::exit(4);
}

#define CHECK_HR(expr)                         \
    do                                         \
    {                                          \
        HRESULT const hr_ = (expr);            \
        if (FAILED(hr_))                       \
            fail(#expr, hr_);                  \
    } while (false)

std::string narrow(wchar_t const* w)
{
    std::string out;
    for (; *w != 0; ++w)
        out += *w < 128 ? char(*w) : '?';
    return out;
}

ComPtr<ID3D12Resource> buffer(ID3D12Device* device, UINT64 size, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state)
{
    auto const props = D3D12_HEAP_PROPERTIES{heap, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
    auto const desc = D3D12_RESOURCE_DESC{D3D12_RESOURCE_DIMENSION_BUFFER, 0, size, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0},
                                          D3D12_TEXTURE_LAYOUT_ROW_MAJOR, flags};
    ComPtr<ID3D12Resource> r;
    CHECK_HR(device->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&r)));
    return r;
}

ComPtr<ID3D12Resource> upload(ID3D12Device* device, void const* data, UINT64 size)
{
    auto r = buffer(device, size, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
    void* mapped = nullptr;
    CHECK_HR(r->Map(0, nullptr, &mapped));
    std::memcpy(mapped, data, size);
    r->Unmap(0, nullptr);
    return r;
}

ComPtr<ID3D12Resource> structure(ID3D12Device5* device, UINT64 size)
{
    return buffer(device, size, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                  D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
}

void uav_barrier(ID3D12GraphicsCommandList* list, ID3D12Resource* r)
{
    auto b = D3D12_RESOURCE_BARRIER{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = r;
    list->ResourceBarrier(1, &b);
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 3)
    {
        std::printf("usage: repro.exe <shader.dxil> (--null | --stand-in) [--adapter <name part> | --adapter-index <i> | --warp]\n");
        return 4;
    }
    auto const stand_in = std::strcmp(argv[2], "--stand-in") == 0;
    char const* adapter_part = nullptr;
    int adapter_index = -1;
    auto warp = false;
    for (int i = 3; i < argc; ++i)
    {
        if (std::strcmp(argv[i], "--adapter") == 0 && i + 1 < argc)
            adapter_part = argv[++i];
        else if (std::strcmp(argv[i], "--adapter-index") == 0 && i + 1 < argc)
            adapter_index = std::atoi(argv[++i]);
        else if (std::strcmp(argv[i], "--warp") == 0)
            warp = true;
    }

    std::ifstream file(argv[1], std::ios::binary);
    auto const dxil = std::vector<char>(std::istreambuf_iterator<char>(file), {});
    if (dxil.empty())
    {
        std::printf("setup failed: cannot read %s\n", argv[1]);
        return 4;
    }

    ComPtr<IDXGIFactory6> factory;
    CHECK_HR(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIAdapter1> adapter;
    if (warp)
        CHECK_HR(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
    else
    {
        for (UINT i = 0;; ++i)
        {
            ComPtr<IDXGIAdapter1> a;
            if (factory->EnumAdapters1(i, &a) == DXGI_ERROR_NOT_FOUND)
                break;
            DXGI_ADAPTER_DESC1 d;
            a->GetDesc1(&d);
            if (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
                continue;
            if ((adapter_index >= 0 && int(i) == adapter_index) || (adapter_index < 0 && (adapter_part == nullptr || narrow(d.Description).find(adapter_part) != std::string::npos)))
            {
                adapter = a;
                break;
            }
        }
        if (adapter == nullptr)
        {
            std::printf("no such adapter\n");
            return 3;
        }
    }
    DXGI_ADAPTER_DESC1 desc;
    adapter->GetDesc1(&desc);
    LARGE_INTEGER umd = {};
    adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd);
    char version[64];
    std::snprintf(version, sizeof(version), "%u.%u.%u.%u", unsigned(HIWORD(umd.HighPart)), unsigned(LOWORD(umd.HighPart)),
                  unsigned(HIWORD(umd.LowPart)), unsigned(LOWORD(umd.LowPart)));
    adapter_label = narrow(desc.Description) + ", driver " + version;

    ComPtr<ID3D12Device5> device;
    CHECK_HR(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_1, IID_PPV_ARGS(&device)));
    auto options5 = D3D12_FEATURE_DATA_D3D12_OPTIONS5{};
    device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options5, sizeof(options5));
    if (options5.RaytracingTier < D3D12_RAYTRACING_TIER_1_1)
    {
        std::printf("setup failed: no inline ray queries | %s\n", adapter_label.c_str());
        return 4;
    }

    // One table, as sg binds a group: the structure's SRV at t0, the values' UAV at u1.
    D3D12_DESCRIPTOR_RANGE ranges[2] = {
        {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0},
        {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 1, 0, 1},
    };
    auto param = D3D12_ROOT_PARAMETER{};
    param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    param.DescriptorTable = {2, ranges};
    auto const root_desc = D3D12_ROOT_SIGNATURE_DESC{1, &param, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> blob, error;
    CHECK_HR(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error));
    ComPtr<ID3D12RootSignature> root;
    CHECK_HR(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)));
    auto pso_desc = D3D12_COMPUTE_PIPELINE_STATE_DESC{};
    pso_desc.pRootSignature = root.Get();
    pso_desc.CS = {dxil.data(), dxil.size()};
    ComPtr<ID3D12PipelineState> pso;
    CHECK_HR(device->CreateComputePipelineState(&pso_desc, IID_PPV_ARGS(&pso)));

    auto const heap_desc = D3D12_DESCRIPTOR_HEAP_DESC{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    ComPtr<ID3D12DescriptorHeap> heap;
    CHECK_HR(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)));
    auto const step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    ComPtr<ID3D12CommandQueue> queue;
    auto const queue_desc = D3D12_COMMAND_QUEUE_DESC{D3D12_COMMAND_LIST_TYPE_DIRECT, 0, D3D12_COMMAND_QUEUE_FLAG_NONE, 0};
    CHECK_HR(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
    ComPtr<ID3D12CommandAllocator> allocator;
    CHECK_HR(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
    ComPtr<ID3D12GraphicsCommandList4> list;
    CHECK_HR(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)));

    // The stand-in: one tiny triangle under instance mask 0, which no ray's mask meets.
    ComPtr<ID3D12Resource> vertices, instances, blas, tlas, scratch_b, scratch_t;
    if (stand_in)
    {
        float const corners[9] = {0, 0, 0, 1e-3f, 0, 0, 0, 1e-3f, 0};
        vertices = upload(device.Get(), corners, sizeof(corners));
        auto geometry = D3D12_RAYTRACING_GEOMETRY_DESC{};
        geometry.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        geometry.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
        geometry.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
        geometry.Triangles.VertexCount = 3;
        geometry.Triangles.VertexBuffer = {vertices->GetGPUVirtualAddress(), 12};
        auto bottom = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS{};
        bottom.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        bottom.NumDescs = 1;
        bottom.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        bottom.pGeometryDescs = &geometry;
        auto sizes = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO{};
        device->GetRaytracingAccelerationStructurePrebuildInfo(&bottom, &sizes);
        blas = structure(device.Get(), sizes.ResultDataMaxSizeInBytes);
        scratch_b = buffer(device.Get(), sizes.ScratchDataSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                           D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        auto build = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC{blas->GetGPUVirtualAddress(), bottom, 0, scratch_b->GetGPUVirtualAddress()};
        list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
        uav_barrier(list.Get(), blas.Get());

        auto instance = D3D12_RAYTRACING_INSTANCE_DESC{};
        instance.Transform[0][0] = instance.Transform[1][1] = instance.Transform[2][2] = 1.f;
        instance.InstanceMask = 0;
        instance.AccelerationStructure = blas->GetGPUVirtualAddress();
        instances = upload(device.Get(), &instance, sizeof(instance));
        auto top = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS{};
        top.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
        top.NumDescs = 1;
        top.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        top.InstanceDescs = instances->GetGPUVirtualAddress();
        device->GetRaytracingAccelerationStructurePrebuildInfo(&top, &sizes);
        tlas = structure(device.Get(), sizes.ResultDataMaxSizeInBytes);
        scratch_t = buffer(device.Get(), sizes.ScratchDataSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                           D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        build = {tlas->GetGPUVirtualAddress(), top, 0, scratch_t->GetGPUVirtualAddress()};
        list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
        uav_barrier(list.Get(), tlas.Get());
    }

    // t0: the null structure, location 0, or the stand-in
    auto srv = D3D12_SHADER_RESOURCE_VIEW_DESC{};
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.ViewDimension = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
    srv.RaytracingAccelerationStructure.Location = stand_in ? tlas->GetGPUVirtualAddress() : 0;
    auto cpu = heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateShaderResourceView(nullptr, &srv, cpu);

    // u1: a uint per lane
    auto values = buffer(device.Get(), lanes * 4, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                         D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    auto uav = D3D12_UNORDERED_ACCESS_VIEW_DESC{};
    uav.Format = DXGI_FORMAT_UNKNOWN;
    uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    uav.Buffer.NumElements = lanes;
    uav.Buffer.StructureByteStride = 4;
    cpu.ptr += step;
    device->CreateUnorderedAccessView(values.Get(), nullptr, &uav, cpu);

    ID3D12DescriptorHeap* heaps[] = {heap.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(root.Get());
    list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
    list->SetPipelineState(pso.Get());
    list->Dispatch(groups, 1, 1);

    auto readback = buffer(device.Get(), lanes * 4, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    auto to_copy = D3D12_RESOURCE_BARRIER{};
    to_copy.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    to_copy.Transition = {values.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_COPY_SOURCE};
    list->ResourceBarrier(1, &to_copy);
    list->CopyResource(readback.Get(), values.Get());
    CHECK_HR(list->Close());

    ComPtr<ID3D12Fence> fence;
    CHECK_HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);
    queue->Signal(fence.Get(), 1);
    auto const event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    fence->SetEventOnCompletion(1, event);
    auto const waited = WaitForSingleObject(event, 10'000);
    auto const removed = device->GetDeviceRemovedReason();
    if (removed != S_OK)
    {
        std::printf("HUNG: device removed (0x%08lX) | %s\n", static_cast<unsigned long>(removed), adapter_label.c_str());
        return 1;
    }
    if (waited != WAIT_OBJECT_0)
    {
        std::printf("HUNG: the dispatch did not finish in 10 s | %s\n", adapter_label.c_str());
        return 1;
    }

    std::uint32_t* mapped = nullptr;
    auto const range = D3D12_RANGE{0, lanes * 4};
    CHECK_HR(readback->Map(0, &range, reinterpret_cast<void**>(&mapped)));
    UINT misses = 0, first_other = UINT(-1);
    for (UINT i = 0; i < lanes; ++i)
        if (mapped[i] == 2)
            ++misses;
        else if (first_other == UINT(-1))
            first_other = i;
    if (misses == lanes)
    {
        std::printf("right: all %u lanes missed | %s\n", lanes, adapter_label.c_str());
        return 0;
    }
    std::printf("WRONG: %u of %u lanes missed, lane %u stored %u | %s\n", misses, lanes, first_other, mapped[first_other], adapter_label.c_str());
    return 2;
}
