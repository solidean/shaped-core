// An in-place update of a procedural (AABB) BLAS, on D3D12 alone.
//
//     repro.exe <candidates.dxil> --boxes <n> --mode (built | update | update-same | rebuild) [--separate] [--warp | --adapter-index <i>]
//
// Box k spans x from 2k to 2k + 2 and y and z from 0 to 2, one geometry of n opaque AABBs, built with PREFER_FAST_TRACE | ALLOW_UPDATE.
// "Moved" is every box shifted by +20 along x, past every ray.
//   built        traces the BLAS as built
//   update       builds it, updates it in place (PERFORM_UPDATE, source = destination) to the moved boxes, and traces
//   update-same  the same update from the boxes as built, which changes nothing
//   rebuild      builds the moved boxes outright, the control for `update`
// `--separate` submits and waits for the build before recording the update; otherwise both share one list, a UAV barrier between.
// Sixteen rays run along +z at x = 0.25 + 0.5 * lane; each lane stores a bit per primitive that became a candidate.
//
// Exit codes: 0 every lane right, 2 a lane wrong, 3 no such adapter, 4 the setup failed.
// The line printed is `<result> | <adapter>, driver <version>`.
//
// Built with -DREPRO_AGILITY=<version>, the exe exports D3D12SDKVersion and loads the Agility runtime from .\D3D12\.

#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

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

#ifdef REPRO_AGILITY
extern "C"
{
__declspec(dllexport) extern UINT const D3D12SDKVersion = REPRO_AGILITY;
__declspec(dllexport) extern char const* D3D12SDKPath = ".\\D3D12\\";
}
#endif

using Microsoft::WRL::ComPtr;

namespace
{
constexpr UINT lanes = 16;
constexpr float shift = 20.f;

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

ComPtr<ID3D12Resource> uav_buffer(ID3D12Device* device, UINT64 size, D3D12_RESOURCE_STATES state)
{
    return buffer(device, size, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, state);
}

void uav_barrier(ID3D12GraphicsCommandList* list, ID3D12Resource* r)
{
    auto b = D3D12_RESOURCE_BARRIER{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = r;
    list->ResourceBarrier(1, &b);
}

/// Box k of `n`, shifted by `dx` along x, as six floats.
std::vector<float> boxes(int n, float dx)
{
    auto out = std::vector<float>();
    for (int k = 0; k < n; ++k)
        for (float const f : {2.f * float(k) + dx, 0.f, 0.f, 2.f * float(k) + 2.f + dx, 2.f, 2.f})
            out.push_back(f);
    return out;
}

struct gpu
{
    ComPtr<ID3D12Device5> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList4> list;
    ComPtr<ID3D12Fence> fence;
    UINT64 fence_value = 0;

    void submit_and_wait()
    {
        CHECK_HR(list->Close());
        ID3D12CommandList* lists[] = {list.Get()};
        queue->ExecuteCommandLists(1, lists);
        CHECK_HR(queue->Signal(fence.Get(), ++fence_value));
        auto const event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        CHECK_HR(fence->SetEventOnCompletion(fence_value, event));
        if (WaitForSingleObject(event, 30'000) != WAIT_OBJECT_0)
            fail("the GPU did not finish in 30 s", device->GetDeviceRemovedReason());
        CloseHandle(event);
        CHECK_HR(device->GetDeviceRemovedReason());
        CHECK_HR(allocator->Reset());
        CHECK_HR(list->Reset(allocator.Get(), nullptr));
    }
};
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::printf("usage: repro.exe <candidates.dxil> --boxes <n> --mode (built | update | update-same | rebuild) [--separate] "
                    "[--warp | --adapter-index <i>]\n");
        return 4;
    }
    int n = 2;
    std::string mode = "update";
    auto separate = false;
    auto warp = false;
    int adapter_index = 0;
    for (int i = 2; i < argc; ++i)
    {
        if (std::strcmp(argv[i], "--boxes") == 0 && i + 1 < argc)
            n = std::atoi(argv[++i]);
        else if (std::strcmp(argv[i], "--mode") == 0 && i + 1 < argc)
            mode = argv[++i];
        else if (std::strcmp(argv[i], "--separate") == 0)
            separate = true;
        else if (std::strcmp(argv[i], "--warp") == 0)
            warp = true;
        else if (std::strcmp(argv[i], "--adapter-index") == 0 && i + 1 < argc)
            adapter_index = std::atoi(argv[++i]);
    }
    if (n < 1 || n > 4)
    {
        std::printf("setup failed: --boxes must be 1 to 4\n");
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
    if (warp)
        CHECK_HR(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
    else
    {
        int seen = 0;
        for (UINT i = 0;; ++i)
        {
            ComPtr<IDXGIAdapter1> a;
            if (factory->EnumAdapters1(i, &a) == DXGI_ERROR_NOT_FOUND)
                break;
            DXGI_ADAPTER_DESC1 d;
            a->GetDesc1(&d);
            if (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
                continue;
            if (seen++ == adapter_index)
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

    auto g = gpu();
    CHECK_HR(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_1, IID_PPV_ARGS(&g.device)));
    auto options5 = D3D12_FEATURE_DATA_D3D12_OPTIONS5{};
    g.device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options5, sizeof(options5));
    if (options5.RaytracingTier < D3D12_RAYTRACING_TIER_1_1)
    {
        std::printf("setup failed: no inline ray queries | %s\n", adapter_label.c_str());
        return 4;
    }
    auto* const device = g.device.Get();
    auto const queue_desc = D3D12_COMMAND_QUEUE_DESC{D3D12_COMMAND_LIST_TYPE_DIRECT, 0, D3D12_COMMAND_QUEUE_FLAG_NONE, 0};
    CHECK_HR(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&g.queue)));
    CHECK_HR(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g.allocator)));
    CHECK_HR(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g.allocator.Get(), nullptr, IID_PPV_ARGS(&g.list)));
    CHECK_HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g.fence)));
    auto* const list = g.list.Get();

    // the BLAS: one geometry of n opaque boxes
    auto const built_boxes = boxes(n, mode == "rebuild" ? shift : 0.f);
    auto const update_boxes = boxes(n, mode == "update" ? shift : 0.f);
    auto const built_input = upload(device, built_boxes.data(), built_boxes.size() * 4);
    auto const update_input = upload(device, update_boxes.data(), update_boxes.size() * 4);
    auto geometry = D3D12_RAYTRACING_GEOMETRY_DESC{};
    geometry.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_PROCEDURAL_PRIMITIVE_AABBS;
    geometry.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
    geometry.AABBs.AABBCount = UINT64(n);
    geometry.AABBs.AABBs = {built_input->GetGPUVirtualAddress(), sizeof(D3D12_RAYTRACING_AABB)};
    auto bottom = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS{};
    bottom.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    bottom.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE
                   | D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE;
    bottom.NumDescs = 1;
    bottom.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    bottom.pGeometryDescs = &geometry;
    auto sizes = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO{};
    device->GetRaytracingAccelerationStructurePrebuildInfo(&bottom, &sizes);
    auto const blas = uav_buffer(device, sizes.ResultDataMaxSizeInBytes, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
    auto const build_scratch = uav_buffer(device, sizes.ScratchDataSizeInBytes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    auto const update_scratch = uav_buffer(device, (std::max)(sizes.UpdateScratchDataSizeInBytes, UINT64(256)), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    auto build = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC{blas->GetGPUVirtualAddress(), bottom, 0, build_scratch->GetGPUVirtualAddress()};
    list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    uav_barrier(list, blas.Get());

    if (mode == "update" || mode == "update-same")
    {
        if (separate)
            g.submit_and_wait();
        geometry.AABBs.AABBs.StartAddress = update_input->GetGPUVirtualAddress();
        bottom.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
        auto const update = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC{
            blas->GetGPUVirtualAddress(), bottom, blas->GetGPUVirtualAddress(), update_scratch->GetGPUVirtualAddress()};
        list->BuildRaytracingAccelerationStructure(&update, 0, nullptr);
        uav_barrier(list, blas.Get());
    }

    // the TLAS: the BLAS once, untransformed
    auto instance = D3D12_RAYTRACING_INSTANCE_DESC{};
    instance.Transform[0][0] = instance.Transform[1][1] = instance.Transform[2][2] = 1.f;
    instance.InstanceMask = 0xff;
    instance.AccelerationStructure = blas->GetGPUVirtualAddress();
    auto const instances = upload(device, &instance, sizeof(instance));
    auto top = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS{};
    top.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    top.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
    top.NumDescs = 1;
    top.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    top.InstanceDescs = instances->GetGPUVirtualAddress();
    device->GetRaytracingAccelerationStructurePrebuildInfo(&top, &sizes);
    auto const tlas = uav_buffer(device, sizes.ResultDataMaxSizeInBytes, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
    auto const tlas_scratch = uav_buffer(device, sizes.ScratchDataSizeInBytes, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    build = {tlas->GetGPUVirtualAddress(), top, 0, tlas_scratch->GetGPUVirtualAddress()};
    list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    uav_barrier(list, tlas.Get());

    // the trace: t0 the TLAS, u1 a mask per lane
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
    auto srv = D3D12_SHADER_RESOURCE_VIEW_DESC{};
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.ViewDimension = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
    srv.RaytracingAccelerationStructure.Location = tlas->GetGPUVirtualAddress();
    auto cpu = heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateShaderResourceView(nullptr, &srv, cpu);
    auto const masks = uav_buffer(device, lanes * 4, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    auto uav = D3D12_UNORDERED_ACCESS_VIEW_DESC{};
    uav.Format = DXGI_FORMAT_UNKNOWN;
    uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    uav.Buffer.NumElements = lanes;
    uav.Buffer.StructureByteStride = 4;
    cpu.ptr += step;
    device->CreateUnorderedAccessView(masks.Get(), nullptr, &uav, cpu);

    ID3D12DescriptorHeap* heaps[] = {heap.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(root.Get());
    list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
    list->SetPipelineState(pso.Get());
    list->Dispatch(1, 1, 1);

    auto const readback = buffer(device, lanes * 4, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    auto to_copy = D3D12_RESOURCE_BARRIER{};
    to_copy.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    to_copy.Transition = {masks.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_COPY_SOURCE};
    list->ResourceBarrier(1, &to_copy);
    list->CopyResource(readback.Get(), masks.Get());
    g.submit_and_wait();

    // a lane's ray at x enters box k where 2k <= x <= 2k + 2, of the boxes where the BLAS should now hold them
    auto const traced_shift = (mode == "update" || mode == "rebuild") ? shift : 0.f;
    std::uint32_t* mapped = nullptr;
    auto const range = D3D12_RANGE{0, lanes * 4};
    CHECK_HR(readback->Map(0, &range, reinterpret_cast<void**>(&mapped)));
    std::string got, wanted;
    UINT wrong = 0;
    for (UINT lane = 0; lane < lanes; ++lane)
    {
        auto const x = 0.25f + 0.5f * float(lane);
        auto want = 0u;
        for (int k = 0; k < n; ++k)
            if (2.f * float(k) + traced_shift <= x && x <= 2.f * float(k) + 2.f + traced_shift)
                want |= 1u << k;
        got += "0123456789abcdef"[mapped[lane] & 15];
        wanted += "0123456789abcdef"[want & 15];
        if (mapped[lane] != want)
            ++wrong;
    }
    if (wrong == 0)
    {
        std::printf("right: masks %s | %s\n", got.c_str(), adapter_label.c_str());
        return 0;
    }
    std::printf("WRONG: masks %s, want %s | %s\n", got.c_str(), wanted.c_str(), adapter_label.c_str());
    return 2;
}
