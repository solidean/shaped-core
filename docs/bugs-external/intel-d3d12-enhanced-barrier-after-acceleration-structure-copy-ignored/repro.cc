// A compacted copy of a triangle BLAS, ordered after its copy by a legacy or an enhanced barrier, on D3D12 alone.
//
//     repro.exe <trace.dxil> --mode <m> --barrier <b> [--adapter <name part>]
//
// A square of two triangles at z = 0, x and y in [0, 4], is built with PREFER_FAST_TRACE | ALLOW_UPDATE | ALLOW_COMPACTION,
// in a submission of its own, and its compacted size read back.
// A second list then does what the mode says, builds a TLAS over the result and traces sixteen rays along +z.
//   plain           traces the source
//   compact         copies the source compacted and traces the copy
//   compact-update  copies it compacted, then updates the copy in place to the square lifted to z = 2
// The barrier after the copy, on the copy alone:
//   uav       a legacy UAV barrier
//   buffer    an enhanced buffer barrier, from the copy's sync and the structure's write to a build's read and write
//   global    the same as an enhanced global barrier
//   all       the buffer barrier from SYNC_ALL
//   none      no barrier, which D3D12 forbids, as the negative control
// Lanes 0 to 7 must hit at t = 1, or t = 3 after an update; lanes 8 to 15 must miss.
//
// Exit codes: 0 right, 1 the device hung or was removed, 2 a lane wrong, 3 no such adapter, 4 setup failed.

#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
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
constexpr UINT lanes = 16;
std::string adapter_label;
ComPtr<ID3D12Device5> g_device;

[[noreturn]] void fail(char const* what, HRESULT hr)
{
    if (g_device && g_device->GetDeviceRemovedReason() != S_OK)
    {
        std::printf("HUNG: %s, device removed (0x%08lX) | %s\n", what,
                    static_cast<unsigned long>(g_device->GetDeviceRemovedReason()), adapter_label.c_str());
        std::exit(1);
    }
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

ComPtr<ID3D12Resource> buffer(UINT64 size, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state)
{
    auto const props = D3D12_HEAP_PROPERTIES{heap, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
    auto const desc = D3D12_RESOURCE_DESC{D3D12_RESOURCE_DIMENSION_BUFFER, 0, size, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0},
                                          D3D12_TEXTURE_LAYOUT_ROW_MAJOR, flags};
    ComPtr<ID3D12Resource> r;
    CHECK_HR(g_device->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&r)));
    return r;
}

ComPtr<ID3D12Resource> upload(void const* data, UINT64 size)
{
    auto r = buffer(size, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
    void* mapped = nullptr;
    CHECK_HR(r->Map(0, nullptr, &mapped));
    std::memcpy(mapped, data, size);
    r->Unmap(0, nullptr);
    return r;
}

ComPtr<ID3D12Resource> uav(UINT64 size, D3D12_RESOURCE_STATES state)
{
    return buffer(size, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, state);
}

ComPtr<ID3D12Resource> structure(UINT64 size)
{
    return uav(size, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
}

void uav_barrier(ID3D12GraphicsCommandList* list, ID3D12Resource* r)
{
    auto b = D3D12_RESOURCE_BARRIER{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = r;
    list->ResourceBarrier(1, &b);
}

void transition(ID3D12GraphicsCommandList* list, ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
    auto b = D3D12_RESOURCE_BARRIER{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
    list->ResourceBarrier(1, &b);
}

// The barrier the test is about: after the copy, before a build reads or updates the copy.
void barrier_after_copy(ID3D12GraphicsCommandList4* list, ID3D12Resource* copy, std::string const& kind)
{
    if (kind == "none")
        return;
    if (kind == "uav")
    {
        uav_barrier(list, copy);
        return;
    }
    ComPtr<ID3D12GraphicsCommandList7> list7;
    CHECK_HR(list->QueryInterface(IID_PPV_ARGS(&list7)));
    auto const sync_before = kind == "all" ? D3D12_BARRIER_SYNC_ALL : D3D12_BARRIER_SYNC_COPY_RAYTRACING_ACCELERATION_STRUCTURE;
    auto const access_after
        = D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_READ | D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE;
    auto group = D3D12_BARRIER_GROUP{};
    auto global = D3D12_GLOBAL_BARRIER{};
    auto buf = D3D12_BUFFER_BARRIER{};
    if (kind == "global")
    {
        global.SyncBefore = sync_before;
        global.AccessBefore = D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE;
        global.SyncAfter = D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE;
        global.AccessAfter = access_after;
        group.Type = D3D12_BARRIER_TYPE_GLOBAL;
        group.NumBarriers = 1;
        group.pGlobalBarriers = &global;
    }
    else
    {
        buf.SyncBefore = sync_before;
        buf.AccessBefore = D3D12_BARRIER_ACCESS_RAYTRACING_ACCELERATION_STRUCTURE_WRITE;
        buf.SyncAfter = D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE;
        buf.AccessAfter = access_after;
        buf.pResource = copy;
        buf.Size = UINT64_MAX;
        group.Type = D3D12_BARRIER_TYPE_BUFFER;
        group.NumBarriers = 1;
        group.pBufferBarriers = &buf;
    }
    list7->Barrier(1, &group);
}

struct gpu
{
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList4> list;
    ComPtr<ID3D12Fence> fence;
    UINT64 value = 0;

    void submit_and_wait(char const* what)
    {
        CHECK_HR(list->Close());
        ID3D12CommandList* lists[] = {list.Get()};
        queue->ExecuteCommandLists(1, lists);
        CHECK_HR(queue->Signal(fence.Get(), ++value));
        auto const event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        CHECK_HR(fence->SetEventOnCompletion(value, event));
        auto const waited = WaitForSingleObject(event, 20'000);
        CloseHandle(event);
        if (g_device->GetDeviceRemovedReason() != S_OK || waited != WAIT_OBJECT_0)
            fail(what, g_device->GetDeviceRemovedReason());
        CHECK_HR(allocator->Reset());
        CHECK_HR(list->Reset(allocator.Get(), nullptr));
    }
};
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::printf("usage: repro.exe <trace.dxil> --mode <m> --barrier <b> [--adapter <name part>]\n");
        return 4;
    }
    std::string mode = "compact";
    std::string barrier = "uav";
    char const* adapter_part = nullptr;
    for (int i = 2; i < argc; ++i)
    {
        if (std::strcmp(argv[i], "--mode") == 0 && i + 1 < argc)
            mode = argv[++i];
        else if (std::strcmp(argv[i], "--barrier") == 0 && i + 1 < argc)
            barrier = argv[++i];
        else if (std::strcmp(argv[i], "--adapter") == 0 && i + 1 < argc)
            adapter_part = argv[++i];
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
    for (UINT i = 0;; ++i)
    {
        ComPtr<IDXGIAdapter1> a;
        if (factory->EnumAdapters1(i, &a) == DXGI_ERROR_NOT_FOUND)
            break;
        DXGI_ADAPTER_DESC1 d;
        a->GetDesc1(&d);
        if ((d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0
            && (adapter_part == nullptr || narrow(d.Description).find(adapter_part) != std::string::npos))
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
    DXGI_ADAPTER_DESC1 desc;
    adapter->GetDesc1(&desc);
    LARGE_INTEGER umd = {};
    adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd);
    char version[64];
    std::snprintf(version, sizeof(version), "%u.%u.%u.%u", unsigned(HIWORD(umd.HighPart)), unsigned(LOWORD(umd.HighPart)),
                  unsigned(HIWORD(umd.LowPart)), unsigned(LOWORD(umd.LowPart)));
    adapter_label = narrow(desc.Description) + ", driver " + version;

    CHECK_HR(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_1, IID_PPV_ARGS(&g_device)));
    auto* const device = g_device.Get();
    auto options5 = D3D12_FEATURE_DATA_D3D12_OPTIONS5{};
    device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options5, sizeof(options5));
    auto options12 = D3D12_FEATURE_DATA_D3D12_OPTIONS12{};
    device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12, &options12, sizeof(options12));
    if (options5.RaytracingTier < D3D12_RAYTRACING_TIER_1_1)
    {
        std::printf("setup failed: no inline ray queries | %s\n", adapter_label.c_str());
        return 4;
    }
    if (!options12.EnhancedBarriersSupported && barrier != "uav" && barrier != "none")
    {
        std::printf("setup failed: no enhanced barriers | %s\n", adapter_label.c_str());
        return 4;
    }
    auto g = gpu();
    auto const queue_desc = D3D12_COMMAND_QUEUE_DESC{D3D12_COMMAND_LIST_TYPE_DIRECT, 0, D3D12_COMMAND_QUEUE_FLAG_NONE, 0};
    CHECK_HR(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&g.queue)));
    CHECK_HR(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g.allocator)));
    CHECK_HR(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g.allocator.Get(), nullptr, IID_PPV_ARGS(&g.list)));
    CHECK_HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g.fence)));
    auto* const list = g.list.Get();

    // the source: built in a submission of its own, its compacted size read back
    float const square[] = {0, 0, 0, 4, 0, 0, 0, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0};
    float const lifted[] = {0, 0, 2, 4, 0, 2, 0, 4, 2, 4, 0, 2, 4, 4, 2, 0, 4, 2};
    auto const square_input = upload(square, sizeof(square));
    auto const lifted_input = upload(lifted, sizeof(lifted));
    auto geometry = D3D12_RAYTRACING_GEOMETRY_DESC{};
    geometry.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
    geometry.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
    geometry.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
    geometry.Triangles.VertexCount = 6;
    geometry.Triangles.VertexBuffer = {square_input->GetGPUVirtualAddress(), 12};
    auto bottom = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS{};
    bottom.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    bottom.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE
                 | D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE
                 | D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION;
    bottom.NumDescs = 1;
    bottom.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    bottom.pGeometryDescs = &geometry;
    auto sizes = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO{};
    device->GetRaytracingAccelerationStructurePrebuildInfo(&bottom, &sizes);
    auto const full_size = sizes.ResultDataMaxSizeInBytes;
    auto const source = structure(full_size);
    auto const build_scratch = uav(sizes.ScratchDataSizeInBytes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    auto const update_scratch
        = uav((std::max)(sizes.UpdateScratchDataSizeInBytes, UINT64(256)), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    auto const size_out = uav(8, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    auto const size_back = buffer(8, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    auto build = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC{source->GetGPUVirtualAddress(), bottom, 0,
                                                                    build_scratch->GetGPUVirtualAddress()};
    list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    uav_barrier(list, source.Get());
    auto const post = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC{
        size_out->GetGPUVirtualAddress(), D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE};
    auto const source_address = source->GetGPUVirtualAddress();
    list->EmitRaytracingAccelerationStructurePostbuildInfo(&post, 1, &source_address);
    transition(list, size_out.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyResource(size_back.Get(), size_out.Get());
    g.submit_and_wait("the build");
    UINT64* mapped_size = nullptr;
    CHECK_HR(size_back->Map(0, nullptr, reinterpret_cast<void**>(&mapped_size)));
    auto const compacted_size = *mapped_size;
    size_back->Unmap(0, nullptr);

    // the second list: what the mode says, then a TLAS and the trace
    ComPtr<ID3D12Resource> copy;
    ID3D12Resource* traced = source.Get();
    auto updated = false;
    if (mode == "compact" || mode == "compact-update")
    {
        copy = structure(compacted_size);
        list->CopyRaytracingAccelerationStructure(copy->GetGPUVirtualAddress(), source->GetGPUVirtualAddress(),
                                                  D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_COMPACT);
        barrier_after_copy(list, copy.Get(), barrier);
        traced = copy.Get();
        if (mode == "compact-update")
        {
            auto update_inputs = bottom;
            update_inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
            auto update_geometry = geometry;
            update_geometry.Triangles.VertexBuffer.StartAddress = lifted_input->GetGPUVirtualAddress();
            update_inputs.pGeometryDescs = &update_geometry;
            auto const d = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC{
                copy->GetGPUVirtualAddress(), update_inputs, copy->GetGPUVirtualAddress(), update_scratch->GetGPUVirtualAddress()};
            list->BuildRaytracingAccelerationStructure(&d, 0, nullptr);
            uav_barrier(list, copy.Get());
            updated = true;
        }
    }
    else if (mode != "plain")
    {
        std::printf("setup failed: no mode %s\n", mode.c_str());
        return 4;
    }

    auto instance = D3D12_RAYTRACING_INSTANCE_DESC{};
    instance.Transform[0][0] = instance.Transform[1][1] = instance.Transform[2][2] = 1.f;
    instance.InstanceMask = 0xff;
    instance.AccelerationStructure = traced->GetGPUVirtualAddress();
    auto const instances = upload(&instance, sizeof(instance));
    auto top = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS{};
    top.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    top.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
    top.NumDescs = 1;
    top.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    top.InstanceDescs = instances->GetGPUVirtualAddress();
    device->GetRaytracingAccelerationStructurePrebuildInfo(&top, &sizes);
    auto const tlas = structure(sizes.ResultDataMaxSizeInBytes);
    auto const tlas_scratch = uav(sizes.ScratchDataSizeInBytes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    build = {tlas->GetGPUVirtualAddress(), top, 0, tlas_scratch->GetGPUVirtualAddress()};
    list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    uav_barrier(list, tlas.Get());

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
    auto srv = D3D12_SHADER_RESOURCE_VIEW_DESC{};
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.ViewDimension = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
    srv.RaytracingAccelerationStructure.Location = tlas->GetGPUVirtualAddress();
    auto cpu = heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateShaderResourceView(nullptr, &srv, cpu);
    auto const ts = uav(lanes * 4, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    auto uav_desc = D3D12_UNORDERED_ACCESS_VIEW_DESC{};
    uav_desc.Format = DXGI_FORMAT_UNKNOWN;
    uav_desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    uav_desc.Buffer.NumElements = lanes;
    uav_desc.Buffer.StructureByteStride = 4;
    cpu.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    device->CreateUnorderedAccessView(ts.Get(), nullptr, &uav_desc, cpu);
    ID3D12DescriptorHeap* heaps[] = {heap.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(root.Get());
    list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
    list->SetPipelineState(pso.Get());
    list->Dispatch(1, 1, 1);
    auto const readback = buffer(lanes * 4, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    transition(list, ts.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyResource(readback.Get(), ts.Get());
    g.submit_and_wait("the second list");

    float* got = nullptr;
    CHECK_HR(readback->Map(0, nullptr, reinterpret_cast<void**>(&got)));
    auto const want_t = updated ? 3.f : 1.f;
    auto wrong = 0;
    std::string line;
    for (UINT lane = 0; lane < lanes; ++lane)
    {
        auto const want = lane < 8 ? want_t : 0.f;
        line += got[lane] == 0.f ? '.' : char('0' + int(std::lround(got[lane])) % 10);
        if (std::abs(got[lane] - want) > 1e-4f)
            ++wrong;
    }
    std::printf("%s: t %s (compacted %llu of %llu bytes) | %s\n", wrong == 0 ? "right" : "WRONG", line.c_str(),
                static_cast<unsigned long long>(compacted_size), static_cast<unsigned long long>(full_size),
                adapter_label.c_str());
    return wrong == 0 ? 0 : 2;
}
