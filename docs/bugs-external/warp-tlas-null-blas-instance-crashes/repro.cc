// A TLAS instance naming no BLAS on WARP, on D3D12 alone.
//
//     repro.exe <shader.dxil> (--valid | --null | --null-build-only) [--threads N --trials M]
//
// `--threads N --trials M` runs M trials on each of N devices at once, as a test runner's contexts do.
// One BLAS, the square [0, 4]^2 at z = 0 as two triangles, and a TLAS of two instances of it:
// instance 0 (InstanceID 10) where the BLAS is, instance 1 (InstanceID 20) 4 along x.
// `--valid` traces that: the 32 lanes with x < 4 must meet instance 0, the other 32 instance 1.
// `--null` gives instance 1 an AccelerationStructure of 0, which D3D12 defines as an instance that is never hit:
// the 32 lanes with x < 4 must still meet instance 0, and the other 32 nothing.
// `--null-build-only` builds that TLAS and traces nothing, which tells a fault in the build from one in the trace.
//
// The instance descriptions are uploaded from the CPU, so what the build reads is beyond doubt.
// Runs on the WARP adapter, which is whatever d3d10warp.dll the process loads: one beside the executable wins over
// the system's.
//
// Exit codes: 0 the lanes stored what the mode expects, 2 they did not, 4 the setup failed or the device was removed.
// A fault inside WARP ends the process with its own code instead.
// The line printed is `<result>: <lanes on instance 0> / <lanes on instance 1> | <adapter>, driver <version>`.

#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")

using Microsoft::WRL::ComPtr;

namespace
{
constexpr UINT lanes = 64;

thread_local std::string adapter_label;

[[noreturn]] void fail(char const* what, HRESULT hr)
{
    std::printf("setup failed: %s (0x%08lX) | %s\n", what, static_cast<unsigned long>(hr), adapter_label.c_str());
    std::fflush(stdout);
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

/// One device, one BLAS, one TLAS, and the trace through it; returns the exit code the mode's result deserves.
int trial(std::vector<char> const& dxil, bool is_null, bool traces, std::string& line)
{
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

    // the square [0, 4]^2 at z = 0, as two triangles
    float const vertices[18] = {0, 0, 0, 4, 0, 0, 0, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0};
    auto const vertex_input = upload(device.Get(), vertices, sizeof(vertices));

    auto geometry = D3D12_RAYTRACING_GEOMETRY_DESC{};
    geometry.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
    geometry.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
    geometry.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
    geometry.Triangles.VertexCount = 6;
    geometry.Triangles.VertexBuffer = {vertex_input->GetGPUVirtualAddress(), 12};
    auto bottom = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS{};
    bottom.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    bottom.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
    bottom.NumDescs = 1;
    bottom.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    bottom.pGeometryDescs = &geometry;
    auto sizes = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO{};
    device->GetRaytracingAccelerationStructurePrebuildInfo(&bottom, &sizes);
    auto const blas = structure(device.Get(), sizes.ResultDataMaxSizeInBytes);
    auto const bottom_scratch = scratch(device.Get(), sizes.ScratchDataSizeInBytes);
    auto build = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC{blas->GetGPUVirtualAddress(), bottom, 0, bottom_scratch->GetGPUVirtualAddress()};
    list->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    uav_barrier(list.Get(), blas.Get());

    D3D12_RAYTRACING_INSTANCE_DESC instances[2] = {};
    for (auto i = 0; i < 2; ++i)
    {
        instances[i].Transform[0][0] = instances[i].Transform[1][1] = instances[i].Transform[2][2] = 1.f;
        instances[i].InstanceMask = 0xFF;
        instances[i].AccelerationStructure = blas->GetGPUVirtualAddress();
    }
    instances[0].InstanceID = 10;
    instances[1].InstanceID = 20;
    instances[1].Transform[0][3] = 4.f;
    // D3D12: an instance whose AccelerationStructure is 0 is inactive, and no ray meets it
    if (is_null)
        instances[1].AccelerationStructure = 0;
    auto const instance_input = upload(device.Get(), instances, sizeof(instances));

    auto top = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS{};
    top.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    top.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
    top.NumDescs = 2;
    top.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    top.InstanceDescs = instance_input->GetGPUVirtualAddress();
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

    auto readback = buffer(device.Get(), lanes * 4, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    if (traces)
    {
        ID3D12DescriptorHeap* heaps[] = {heap.Get()};
        list->SetDescriptorHeaps(1, heaps);
        list->SetComputeRootSignature(root.Get());
        list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
        list->SetPipelineState(pso.Get());
        list->Dispatch(1, 1, 1);

        auto to_copy = D3D12_RESOURCE_BARRIER{};
        to_copy.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        to_copy.Transition = {values.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                              D3D12_RESOURCE_STATE_COPY_SOURCE};
        list->ResourceBarrier(1, &to_copy);
        list->CopyResource(readback.Get(), values.Get());
    }
    CHECK_HR(list->Close());

    ComPtr<ID3D12Fence> fence;
    CHECK_HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);
    queue->Signal(fence.Get(), 1);
    auto const event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    fence->SetEventOnCompletion(1, event);
    if (WaitForSingleObject(event, 30'000) != WAIT_OBJECT_0 || device->GetDeviceRemovedReason() != S_OK)
        fail("the work did not finish", device->GetDeviceRemovedReason());

    CloseHandle(event);
    if (!traces)
    {
        line = "right: built | " + adapter_label;
        return 0;
    }

    std::uint32_t* mapped = nullptr;
    auto const range = D3D12_RANGE{0, lanes * 4};
    CHECK_HR(readback->Map(0, &range, reinterpret_cast<void**>(&mapped)));
    UINT on_first = 0, on_second = 0, elsewhere = 0;
    for (UINT i = 0; i < lanes; ++i)
    {
        auto const x = i % 8;
        auto const want = x < 4 ? 11u : is_null ? 0u : 21u;
        if (mapped[i] == 11)
            ++on_first;
        else if (mapped[i] == 21)
            ++on_second;
        if (mapped[i] != want)
            ++elsewhere;
    }
    readback->Unmap(0, nullptr);
    auto const right = elsewhere == 0;
    char text[64];
    std::snprintf(text, sizeof(text), "%s: %u / %u | ", right ? "right" : "WRONG", on_first, on_second);
    line = text + adapter_label;
    return right ? 0 : 2;
}

int main(int argc, char** argv)
{
    if (argc < 3)
    {
        std::printf("usage: repro.exe <shader.dxil> (--valid | --null | --null-build-only) [--threads N --trials M]\n");
        return 4;
    }
    auto const mode = std::string(argv[2]);
    auto const is_null = mode == "--null" || mode == "--null-build-only";
    auto const traces = mode != "--null-build-only";
    if (!is_null && mode != "--valid")
    {
        std::printf("setup failed: unknown mode %s\n", argv[2]);
        return 4;
    }
    // several devices of one process at once, each running trials one after another, as a test runner's contexts do
    auto threads = 1;
    auto trials = 1;
    for (auto i = 3; i + 1 < argc; i += 2)
    {
        if (std::string(argv[i]) == "--threads")
            threads = std::atoi(argv[i + 1]);
        else if (std::string(argv[i]) == "--trials")
            trials = std::atoi(argv[i + 1]);
    }

    std::ifstream file(argv[1], std::ios::binary);
    auto const dxil = std::vector<char>(std::istreambuf_iterator<char>(file), {});
    if (dxil.empty())
    {
        std::printf("setup failed: cannot read %s\n", argv[1]);
        return 4;
    }

    auto worst = std::atomic<int>(0);
    auto last_line = std::string();
    auto line_lock = std::mutex();
    auto workers = std::vector<std::thread>();
    for (auto t = 0; t < threads; ++t)
        workers.emplace_back(
            [&]
            {
                for (auto k = 0; k < trials; ++k)
                {
                    auto line = std::string();
                    auto const code = trial(dxil, is_null, traces, line);
                    auto const lock = std::lock_guard(line_lock);
                    if (code > worst)
                        worst = code;
                    if (code != 0 || last_line.empty())
                        last_line = line;
                }
            });
    for (auto& w : workers)
        w.join();
    std::printf("%s\n", last_line.c_str());
    return worst;
}
