// One compute shader on D3D12 alone: each lane traces a ray by an inline query, and where it hits, reads three vertices' colors
// of a mesh a hash picks, as a renderer's mesh table names it, through a branch on the mesh's vertex format.
//
//     repro.exe <shader.dxil> [--lanes n] [--dispatches n] [--instances n] [--debug] [--adapter <name part> | --warp]
//
// The array of raw buffers is declared 8192 long and holds 48 pages of vertices and their indices, page p of format p % 3:
// 2 packed, 24 bytes a vertex; 1 compact, 12, its indices 16 bits each; 0 full, 48. Every word of them is random.
// Three structures of 256 triangles strewn over a square meter, not opaque, are placed as `instances` instances,
// each with a record naming a random page, over a square grid of cells a meter wide, which the rays fall straight down on.
// What each lane read is hashed and printed, with the time from submitting the work to its completion.
//
// Exit codes: 0 done, 1 the device hung or was removed, 3 no such adapter, 4 the setup failed.
// The line printed is `<result> | <adapter>, driver <version>`.

#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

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
constexpr UINT page_count = 48;
constexpr UINT buffer_count = 2 * page_count; // a page's vertices and its indices, of a table declared 8192 long
constexpr UINT page_vertices = 4096;
constexpr UINT table_size = 8192;
constexpr UINT triangle_count = 256;
constexpr UINT vertex_count = 3 * triangle_count;
std::string label;

[[noreturn]] void fail(char const* what, HRESULT hr)
{
    std::printf("setup failed: %s (0x%08lX) | %s\n", what, static_cast<unsigned long>(hr), label.c_str());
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

ComPtr<ID3D12Resource> buffer(ID3D12Device* device, UINT64 size, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state, bool writable)
{
    auto const props = D3D12_HEAP_PROPERTIES{heap, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
    auto const flags = writable ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
    auto const desc = D3D12_RESOURCE_DESC{D3D12_RESOURCE_DIMENSION_BUFFER, 0, size, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0}, D3D12_TEXTURE_LAYOUT_ROW_MAJOR, flags};
    ComPtr<ID3D12Resource> r;
    CHECK_HR(device->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&r)));
    return r;
}

ComPtr<ID3D12Resource> upload(ID3D12Device* device, void const* data, size_t size)
{
    auto r = buffer(device, size, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, false);
    void* mapped = nullptr;
    CHECK_HR(r->Map(0, nullptr, &mapped));
    std::memcpy(mapped, data, size);
    r->Unmap(0, nullptr);
    return r;
}

/// A structure built from `inputs`, its scratch kept in `keep`.
ComPtr<ID3D12Resource> build(ID3D12Device5* device,
                             ID3D12GraphicsCommandList4* list,
                             D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS const& inputs,
                             std::vector<ComPtr<ID3D12Resource>>& keep)
{
    auto sizes = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO{};
    device->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &sizes);
    auto result = buffer(device, sizes.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, true);
    keep.push_back(buffer(device, sizes.ScratchDataSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, true));
    auto const desc = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC{result->GetGPUVirtualAddress(), inputs, 0, keep.back()->GetGPUVirtualAddress()};
    list->BuildRaytracingAccelerationStructure(&desc, 0, nullptr);
    auto barrier = D3D12_RESOURCE_BARRIER{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    barrier.UAV.pResource = result.Get();
    list->ResourceBarrier(1, &barrier);
    return result;
}

/// shader.sgl's `instance`
struct record
{
    UINT vertices;
    UINT indices;
    UINT first_vertex;
    UINT first_index;
    float grid_origin[3];
    float grid_step;
    UINT packed;
    UINT short_indices;
    UINT pad0;
    UINT pad1;
};
static_assert(sizeof(record) == 48);

/// A page's format by its number: 2 packed (24 bytes a vertex), 1 compact (12, with 16-bit indices), 0 full (48).
UINT format_of(UINT page)
{
    return page % 3;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
        fail("usage: see the top of repro.cc", E_INVALIDARG);
    auto const value_of = [&](char const* name) -> char const*
    {
        for (int i = 2; i + 1 < argc; ++i)
            if (std::strcmp(argv[i], name) == 0)
                return argv[i + 1];
        return nullptr;
    };
    auto const has = [&](char const* name)
    {
        for (int i = 2; i < argc; ++i)
            if (std::strcmp(argv[i], name) == 0)
                return true;
        return false;
    };
    auto const number = [&](char const* name, UINT otherwise) { return value_of(name) != nullptr ? UINT(std::atoi(value_of(name))) : otherwise; };
    auto const lanes = number("--lanes", 1u << 20);
    auto const dispatches = number("--dispatches", 16);
    auto const instance_count = number("--instances", 4096);
    auto const side = UINT(std::ceil(std::sqrt(double(instance_count))));

    std::ifstream file(argv[1], std::ios::binary);
    auto const shader = std::vector<char>(std::istreambuf_iterator<char>(file), {});
    if (shader.empty())
        fail("no shader", E_FAIL);

    if (has("--debug"))
    {
        ComPtr<ID3D12Debug> layer;
        CHECK_HR(D3D12GetDebugInterface(IID_PPV_ARGS(&layer)));
        layer->EnableDebugLayer();
    }
    ComPtr<IDXGIFactory6> factory;
    CHECK_HR(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIAdapter1> adapter;
    if (has("--warp"))
        CHECK_HR(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
    for (UINT i = 0; adapter == nullptr; ++i)
    {
        ComPtr<IDXGIAdapter1> a;
        if (factory->EnumAdapters1(i, &a) == DXGI_ERROR_NOT_FOUND)
        {
            std::printf("no such adapter\n");
            return 3;
        }
        DXGI_ADAPTER_DESC1 d;
        a->GetDesc1(&d);
        auto const* const part = value_of("--adapter");
        if ((d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0 && (part == nullptr || narrow(d.Description).find(part) != std::string::npos))
            adapter = a;
    }
    DXGI_ADAPTER_DESC1 adapter_desc;
    adapter->GetDesc1(&adapter_desc);
    LARGE_INTEGER umd = {};
    adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd);
    char version[64];
    std::snprintf(version, sizeof(version), ", driver %u.%u.%u.%u", unsigned(HIWORD(umd.HighPart)), unsigned(LOWORD(umd.HighPart)), unsigned(HIWORD(umd.LowPart)),
                  unsigned(LOWORD(umd.LowPart)));
    label = narrow(adapter_desc.Description) + version;
    ComPtr<ID3D12Device5> device;
    CHECK_HR(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_1, IID_PPV_ARGS(&device)));
    auto options = D3D12_FEATURE_DATA_D3D12_OPTIONS5{};
    device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options, sizeof(options));
    if (options.RaytracingTier < D3D12_RAYTRACING_TIER_1_1)
        fail("no inline ray queries", E_NOTIMPL);

    // b0 the lane count and the grid's extent as root constants; a table of t1 the structure, t2..t17 the buffers, t18 the records and u19 the results
    D3D12_DESCRIPTOR_RANGE ranges[4] = {};
    ranges[0] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1, 0, 0};
    ranges[1] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, table_size, 2, 0, 1};
    ranges[2] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 2 + table_size, 0, 1 + table_size};
    ranges[3] = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 3 + table_size, 0, 2 + table_size};
    D3D12_ROOT_PARAMETER params[2] = {};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants = {0, 0, 2};
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable = {4, ranges};
    auto const root_desc = D3D12_ROOT_SIGNATURE_DESC{2, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> blob, error;
    CHECK_HR(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error));
    ComPtr<ID3D12RootSignature> root;
    CHECK_HR(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)));
    auto pipeline_desc = D3D12_COMPUTE_PIPELINE_STATE_DESC{};
    pipeline_desc.pRootSignature = root.Get();
    pipeline_desc.CS = {shader.data(), shader.size()};
    ComPtr<ID3D12PipelineState> pipeline;
    CHECK_HR(device->CreateComputePipelineState(&pipeline_desc, IID_PPV_ARGS(&pipeline)));

    ComPtr<ID3D12CommandQueue> queue;
    auto const queue_desc = D3D12_COMMAND_QUEUE_DESC{D3D12_COMMAND_LIST_TYPE_DIRECT, 0, D3D12_COMMAND_QUEUE_FLAG_NONE, 0};
    CHECK_HR(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
    ComPtr<ID3D12CommandAllocator> allocator;
    CHECK_HR(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
    ComPtr<ID3D12GraphicsCommandList4> list;
    CHECK_HR(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)));

    auto state = 1u;
    auto const next = [&]
    {
        state = state * 747796405u + 2891336453u;
        return state >> 8;
    };
    auto const unit = [&] { return float(next()) / 16777216.f; };

    // three structures of triangles strewn over a square meter at heights up to a meter, none opaque
    auto keep = std::vector<ComPtr<ID3D12Resource>>();
    auto structures = std::vector<ComPtr<ID3D12Resource>>();
    for (int s = 0; s < 3; ++s)
    {
        auto corners = std::vector<float>();
        for (UINT t = 0; t < triangle_count; ++t)
        {
            float const x = 0.8f * unit(), y = unit(), z = 0.8f * unit();
            for (float const c : {x, y, z, x + 0.2f, y, z, x, y, z + 0.2f})
                corners.push_back(c);
        }
        keep.push_back(upload(device.Get(), corners.data(), corners.size() * 4));
        auto geometry = D3D12_RAYTRACING_GEOMETRY_DESC{};
        geometry.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        geometry.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_NONE;
        geometry.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
        geometry.Triangles.VertexCount = vertex_count;
        geometry.Triangles.VertexBuffer = {keep.back()->GetGPUVirtualAddress(), 12};
        auto inputs = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS{};
        inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        inputs.NumDescs = 1;
        inputs.pGeometryDescs = &geometry;
        structures.push_back(build(device.Get(), list.Get(), inputs, keep));
    }
    // the instances over a grid of cells a meter wide, each a random structure and a record naming a random buffer
    auto placed = std::vector<D3D12_RAYTRACING_INSTANCE_DESC>(instance_count);
    auto records = std::vector<record>(instance_count);
    for (UINT i = 0; i < instance_count; ++i)
    {
        placed[i].Transform[0][0] = placed[i].Transform[1][1] = placed[i].Transform[2][2] = 1.f;
        placed[i].Transform[0][3] = float(i % side);
        placed[i].Transform[2][3] = float(i / side);
        placed[i].InstanceID = i;
        placed[i].InstanceMask = 0xFF;
        placed[i].AccelerationStructure = structures[next() % 3]->GetGPUVirtualAddress();
        auto const page = next() % page_count;
        records[i] = {};
        records[i].vertices = 2 * page;
        records[i].indices = 2 * page + 1;
        records[i].grid_step = format_of(page) == 0 ? 0.f : 1.f / 2048.f;
        records[i].packed = format_of(page) == 2 ? 1u : 0u;
        records[i].short_indices = format_of(page) == 1 ? 1u : 0u;
    }
    keep.push_back(upload(device.Get(), placed.data(), placed.size() * sizeof(placed[0])));
    auto inputs = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS{};
    inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    inputs.NumDescs = instance_count;
    inputs.InstanceDescs = keep.back()->GetGPUVirtualAddress();
    auto const tlas = build(device.Get(), list.Get(), inputs, keep);

    // the descriptors: the structure, the buffers, the records and the results
    auto const heap_desc = D3D12_DESCRIPTOR_HEAP_DESC{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, table_size + 3, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    ComPtr<ID3D12DescriptorHeap> heap;
    CHECK_HR(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)));
    auto const increment = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto const at = [&](UINT i)
    {
        auto h = heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += SIZE_T(i) * increment;
        return h;
    };
    auto as = D3D12_SHADER_RESOURCE_VIEW_DESC{};
    as.ViewDimension = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
    as.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    as.RaytracingAccelerationStructure.Location = tlas->GetGPUVirtualAddress();
    device->CreateShaderResourceView(nullptr, &as, at(0));
    // each page's vertices random words, and its triangles' corners random vertices of it, 16 bits each for a compact page
    for (UINT page = 0; page < page_count; ++page)
    {
        auto const stride = format_of(page) == 2 ? 24u : format_of(page) == 1 ? 12u : 48u;
        auto words = std::vector<uint32_t>(size_t(stride) * page_vertices / 4);
        for (auto& w : words)
            w = next();
        auto corners = std::vector<uint32_t>();
        if (format_of(page) == 1)
            for (UINT k = 0; k < 3 * triangle_count / 2; ++k)
                corners.push_back((next() % page_vertices) | ((next() % page_vertices) << 16));
        else
            for (UINT k = 0; k < 3 * triangle_count; ++k)
                corners.push_back(next() % page_vertices);
        for (auto const* data : {&words, &corners})
        {
            keep.push_back(upload(device.Get(), data->data(), data->size() * 4));
            auto srv = D3D12_SHADER_RESOURCE_VIEW_DESC{};
            srv.Format = DXGI_FORMAT_R32_TYPELESS;
            srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            srv.Buffer = {0, UINT(data->size()), 0, D3D12_BUFFER_SRV_FLAG_RAW};
            device->CreateShaderResourceView(keep.back().Get(), &srv, at(1 + 2 * page + (data == &words ? 0 : 1)));
        }
    }
    keep.push_back(upload(device.Get(), records.data(), records.size() * sizeof(record)));
    auto rsrv = D3D12_SHADER_RESOURCE_VIEW_DESC{};
    rsrv.Format = DXGI_FORMAT_UNKNOWN;
    rsrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    rsrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    rsrv.Buffer = {0, instance_count, sizeof(record), D3D12_BUFFER_SRV_FLAG_NONE};
    device->CreateShaderResourceView(keep.back().Get(), &rsrv, at(1 + table_size));
    auto const results = buffer(device.Get(), size_t(lanes) * 4, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, true);
    auto uav = D3D12_UNORDERED_ACCESS_VIEW_DESC{};
    uav.Format = DXGI_FORMAT_UNKNOWN;
    uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    uav.Buffer = {0, lanes, 4, 0, D3D12_BUFFER_UAV_FLAG_NONE};
    device->CreateUnorderedAccessView(results.Get(), nullptr, &uav, at(2 + table_size));

    list->SetPipelineState(pipeline.Get());
    list->SetComputeRootSignature(root.Get());
    ID3D12DescriptorHeap* heaps[] = {heap.Get()};
    list->SetDescriptorHeaps(1, heaps);
    struct
    {
        UINT count;
        float extent;
    } const constants = {lanes, float(side)};
    list->SetComputeRoot32BitConstants(0, 2, &constants, 0);
    list->SetComputeRootDescriptorTable(1, heap->GetGPUDescriptorHandleForHeapStart());
    for (UINT d = 0; d < dispatches; ++d)
    {
        list->Dispatch((lanes + 63) / 64, 1, 1);
        auto barrier = D3D12_RESOURCE_BARRIER{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        barrier.UAV.pResource = results.Get();
        list->ResourceBarrier(1, &barrier);
    }
    auto barrier = D3D12_RESOURCE_BARRIER{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {results.Get(), 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE};
    list->ResourceBarrier(1, &barrier);
    auto const readback = buffer(device.Get(), size_t(lanes) * 4, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST, false);
    list->CopyResource(readback.Get(), results.Get());
    CHECK_HR(list->Close());
    ID3D12CommandList* lists[] = {list.Get()};
    LARGE_INTEGER began, ended, frequency;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&began);
    queue->ExecuteCommandLists(1, lists);

    ComPtr<ID3D12Fence> fence;
    CHECK_HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    CHECK_HR(queue->Signal(fence.Get(), 1));
    auto const event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    CHECK_HR(fence->SetEventOnCompletion(1, event));
    if (WaitForSingleObject(event, 30000) != WAIT_OBJECT_0 || FAILED(device->GetDeviceRemovedReason()))
    {
        std::printf("HUNG: device removed (0x%08lX) | %s\n", static_cast<unsigned long>(device->GetDeviceRemovedReason()), label.c_str());
        return 1;
    }
    QueryPerformanceCounter(&ended);
    auto const ms = double(ended.QuadPart - began.QuadPart) * 1000.0 / double(frequency.QuadPart);
    uint32_t const* got = nullptr;
    CHECK_HR(readback->Map(0, nullptr, reinterpret_cast<void**>(const_cast<uint32_t**>(&got))));
    auto h = uint64_t(1469598103934665603ull);
    auto missed = 0u;
    for (UINT i = 0; i < lanes; ++i)
    {
        h = (h ^ got[i]) * 1099511628211ull;
        missed += got[i] == 0xFFFFFFFFu ? 1u : 0u;
    }
    std::printf("hash %016llX, %u of %u rays missed, %u dispatches, %.1f ms | %s\n", static_cast<unsigned long long>(h), missed, lanes, dispatches, ms,
                label.c_str());
    return 0;
}
