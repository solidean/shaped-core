// A procedural BLAS refit on WARP, on D3D12 alone.
//
//     repro.exe <shader.dxil> (--built | --built-moved | --refit-in-place | --refit-into-another)
//
// Two boxes, [0, 2]^3 and [2, 4] x [0, 2] x [0, 2], in one procedural geometry of a BLAS built with ALLOW_UPDATE.
// `--built` traces them as built: the lanes under the first box store 1, those under the second store 2.
// `--built-moved` builds them 10 along x instead, past every ray, so every lane must store 0.
// `--refit-in-place` builds them where they were, then refits the BLAS to the moved boxes with PERFORM_UPDATE and the
// same address as source and destination; every lane must store 0, as for `--built-moved`.
// `--refit-into-another` refits the same way into a second buffer, which is the one traced.
//
// Runs on the WARP adapter, which is whatever d3d10warp.dll the process loads: one beside the executable wins over
// the system's.
//
// Exit codes: 0 the lanes stored what the mode expects, 2 they did not, 4 the setup failed.
// The line printed is `<result>: <lanes under box 1> / <lanes under box 2> | <adapter>, driver <version>`.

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
constexpr UINT lanes = 64;

std::string adapter_label;

[[noreturn]] void fail(char const* what, HRESULT hr)
{
    std::printf("setup failed: %s (0x%08lX) | %s\n", what, static_cast<unsigned long>(hr), adapter_label.c_str());
    std::exit(4);
}

#define CHECK_HR(expr)              \
    do                              \
    {                               \
        HRESULT const hr_ = (expr); \
        if (FAILED(hr_))            \
            fail(#expr, hr_);       \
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

ComPtr<ID3D12Resource> scratch(ID3D12Device5* device, UINT64 size)
{
    return buffer(device, size < 1 ? 1 : size, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                  D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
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
        std::printf("usage: repro.exe <shader.dxil> (--built | --built-moved | --refit-in-place | --refit-into-another)\n");
        return 4;
    }
    auto const mode = std::string(argv[2]);
    auto const refit = mode == "--refit-in-place" || mode == "--refit-into-another";
    auto const in_place = mode == "--refit-in-place";
    auto const expect_hits = mode == "--built";
    if (!refit && mode != "--built" && mode != "--built-moved")
    {
        std::printf("setup failed: unknown mode %s\n", argv[2]);
        return 4;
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
    CHECK_HR(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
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

    // D3D12_RAYTRACING_AABB: min xyz, max xyz
    float const boxes[12] = {0, 0, 0, 2, 2, 2, 2, 0, 0, 4, 2, 2};
    float const moved[12] = {10, 0, 0, 12, 2, 2, 12, 0, 0, 14, 2, 2};
    auto const boxes_input = upload(device.Get(), boxes, sizeof(boxes));
    auto const moved_input = upload(device.Get(), moved, sizeof(moved));

    auto geometry = D3D12_RAYTRACING_GEOMETRY_DESC{};
    geometry.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_PROCEDURAL_PRIMITIVE_AABBS;
    geometry.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_NONE;
    geometry.AABBs.AABBCount = 2;
    geometry.AABBs.AABBs = {(mode == "--built-moved" ? moved_input : boxes_input)->GetGPUVirtualAddress(), 24};
    auto bottom = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS{};
    bottom.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    bottom.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE
                 | D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE;
    bottom.NumDescs = 1;
    bottom.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    bottom.pGeometryDescs = &geometry;
    auto sizes = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO{};
    device->GetRaytracingAccelerationStructurePrebuildInfo(&bottom, &sizes);
    auto const blas = structure(device.Get(), sizes.ResultDataMaxSizeInBytes);
    auto const build_scratch = scratch(device.Get(), sizes.ScratchDataSizeInBytes);
    auto build = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC{blas->GetGPUVirtualAddress(), bottom, 0, build_scratch->GetGPUVirtualAddress()};
    list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    uav_barrier(list.Get(), blas.Get());

    // the refit: the same geometry at the moved boxes, from the BLAS into itself or into a second buffer
    auto traced = blas;
    ComPtr<ID3D12Resource> refit_scratch;
    if (refit)
    {
        if (!in_place)
            traced = structure(device.Get(), sizes.ResultDataMaxSizeInBytes);
        refit_scratch = scratch(device.Get(), sizes.UpdateScratchDataSizeInBytes);
        geometry.AABBs.AABBs.StartAddress = moved_input->GetGPUVirtualAddress();
        bottom.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
        auto update = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC{traced->GetGPUVirtualAddress(), bottom, blas->GetGPUVirtualAddress(),
                                                                         refit_scratch->GetGPUVirtualAddress()};
        list->BuildRaytracingAccelerationStructure(&update, 0, nullptr);
        uav_barrier(list.Get(), traced.Get());
    }

    auto instance = D3D12_RAYTRACING_INSTANCE_DESC{};
    instance.Transform[0][0] = instance.Transform[1][1] = instance.Transform[2][2] = 1.f;
    instance.InstanceMask = 0xFF;
    instance.AccelerationStructure = traced->GetGPUVirtualAddress();
    auto const instances = upload(device.Get(), &instance, sizeof(instance));
    auto top = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS{};
    top.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    top.NumDescs = 1;
    top.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    top.InstanceDescs = instances->GetGPUVirtualAddress();
    device->GetRaytracingAccelerationStructurePrebuildInfo(&top, &sizes);
    auto const tlas = structure(device.Get(), sizes.ResultDataMaxSizeInBytes);
    auto const top_scratch = scratch(device.Get(), sizes.ScratchDataSizeInBytes);
    build = {tlas->GetGPUVirtualAddress(), top, 0, top_scratch->GetGPUVirtualAddress()};
    list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    uav_barrier(list.Get(), tlas.Get());

    auto srv = D3D12_SHADER_RESOURCE_VIEW_DESC{};
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.ViewDimension = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
    srv.RaytracingAccelerationStructure.Location = tlas->GetGPUVirtualAddress();
    auto cpu = heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateShaderResourceView(nullptr, &srv, cpu);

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
    list->Dispatch(1, 1, 1);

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
    if (WaitForSingleObject(event, 30'000) != WAIT_OBJECT_0 || device->GetDeviceRemovedReason() != S_OK)
        fail("the dispatch did not finish", device->GetDeviceRemovedReason());

    std::uint32_t* mapped = nullptr;
    auto const range = D3D12_RANGE{0, lanes * 4};
    CHECK_HR(readback->Map(0, &range, reinterpret_cast<void**>(&mapped)));
    UINT under[3] = {};
    for (UINT i = 0; i < lanes; ++i)
        ++under[mapped[i] < 3 ? mapped[i] : 0];
    // as built, the lower half of the grid lies under the boxes: 16 lanes under each
    auto const right = expect_hits ? under[1] == 16 && under[2] == 16 : under[1] == 0 && under[2] == 0;
    std::printf("%s: %u / %u | %s\n", right ? "right" : "WRONG", under[1], under[2], adapter_label.c_str());
    return right ? 0 : 2;
}
