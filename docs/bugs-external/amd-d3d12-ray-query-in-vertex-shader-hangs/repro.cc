// One inline ray query a ray, from a compute shader and again from a vertex or a pixel shader, on D3D12 alone.
//
//     repro.exe <folder of the .dxil> [--stage vertex | pixel] [--instances n] [--triangles n] [--rays n] [--batch n] [--never] [--debug]
//               [--adapter <name part> | --adapter-index <i> | --warp]
//
// The scene is `instances` copies, side by side along x, of one structure of `triangles` upright-facing triangles strewn over 1 x 1 m.
// Every ray goes straight up from under it, and both stages must give it the same answer.
// By default one instance, 32 triangles and 64 rays, the smallest scene that answered wrong every time and never hung.
// `--batch` draws the rays that many at a time, each draw done before the next begins, rather than all in one draw.
// `--never` leaves the query in the shaders behind a constant that is 0; `--debug` prints what the D3D12 debug layer says.
//
// Exit codes: 0 the stages agree, 1 the device hung or was removed, 2 they disagree, 3 no such adapter, 4 the setup failed.
// The line printed is `<result> | <adapter>, driver <version>`.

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

using Microsoft::WRL::ComPtr;

namespace
{
constexpr UINT side = 64; // the target's, and so at most side * side rays
std::string label;

[[noreturn]] void fail(char const* what, HRESULT hr)
{
    std::printf("setup failed: %s (0x%08lX) | %s\n", what, static_cast<unsigned long>(hr), label.c_str());
    std::exit(4);
}
#define CHECK_HR(expr)               \
    do                               \
    {                                \
        HRESULT const hr_ = (expr);  \
        if (FAILED(hr_))             \
            fail(#expr, hr_);        \
    } while (false)

std::string narrow(wchar_t const* w)
{
    std::string out;
    for (; *w != 0; ++w)
        out += *w < 128 ? char(*w) : '?';
    return out;
}

ComPtr<ID3D12Resource> buffer(ID3D12Device* device, UINT64 size, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state)
{
    auto const props = D3D12_HEAP_PROPERTIES{heap, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
    auto const flags = heap == D3D12_HEAP_TYPE_DEFAULT ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
    auto const desc = D3D12_RESOURCE_DESC{D3D12_RESOURCE_DIMENSION_BUFFER, 0, size, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0}, D3D12_TEXTURE_LAYOUT_ROW_MAJOR, flags};
    ComPtr<ID3D12Resource> r;
    CHECK_HR(device->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&r)));
    return r;
}

template <class T>
ComPtr<ID3D12Resource> upload(ID3D12Device* device, std::vector<T> const& data)
{
    auto r = buffer(device, data.size() * sizeof(T), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    void* mapped = nullptr;
    CHECK_HR(r->Map(0, nullptr, &mapped));
    std::memcpy(mapped, data.data(), data.size() * sizeof(T));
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
    auto result = buffer(device, sizes.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
    keep.push_back(buffer(device, sizes.ScratchDataSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON));
    auto const desc = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC{result->GetGPUVirtualAddress(), inputs, 0, keep.back()->GetGPUVirtualAddress()};
    list->BuildRaytracingAccelerationStructure(&desc, 0, nullptr);
    auto barrier = D3D12_RESOURCE_BARRIER{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    barrier.UAV.pResource = result.Get();
    list->ResourceBarrier(1, &barrier);
    return result;
}

void to_copy_source(ID3D12GraphicsCommandList* list, ID3D12Resource* r, D3D12_RESOURCE_STATES from)
{
    auto barrier = D3D12_RESOURCE_BARRIER{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {r, 0, from, D3D12_RESOURCE_STATE_COPY_SOURCE};
    list->ResourceBarrier(1, &barrier);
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
    auto const pixel = value_of("--stage") != nullptr && std::strcmp(value_of("--stage"), "pixel") == 0;
    auto const instance_count = number("--instances", 1);
    auto const triangle_count = number("--triangles", 32);
    auto const rays = number("--rays", 64);
    if (rays == 0 || rays > side * side || number("--batch", 1) == 0 || instance_count == 0 || triangle_count == 0)
        fail("a count is out of range", E_INVALIDARG);
    auto const read = [&](char const* name)
    {
        std::ifstream file(std::string(argv[1]) + "/" + name + ".dxil", std::ios::binary);
        auto out = std::vector<char>(std::istreambuf_iterator<char>(file), {});
        if (out.empty())
            fail(name, E_FAIL);
        return out;
    };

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
        if ((d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0 && number("--adapter-index", i) == i && (part == nullptr || narrow(d.Description).find(part) != std::string::npos))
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

    // the structure, the compute shader's answers and the constants, all in the root
    D3D12_ROOT_PARAMETER params[3] = {};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[2].Constants = {0, 0, 3};
    auto const root_desc = D3D12_ROOT_SIGNATURE_DESC{3, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> blob, error;
    CHECK_HR(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error));
    ComPtr<ID3D12RootSignature> root;
    CHECK_HR(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)));
    auto const cs = read("cs_main");
    auto const vs = read(pixel ? "vs_names" : "vs_traces");
    auto const ps = read(pixel ? "ps_traces" : "ps_hands_on");
    auto compute_desc = D3D12_COMPUTE_PIPELINE_STATE_DESC{};
    compute_desc.pRootSignature = root.Get();
    compute_desc.CS = {cs.data(), cs.size()};
    ComPtr<ID3D12PipelineState> compute, raster;
    CHECK_HR(device->CreateComputePipelineState(&compute_desc, IID_PPV_ARGS(&compute)));
    auto raster_desc = D3D12_GRAPHICS_PIPELINE_STATE_DESC{};
    raster_desc.pRootSignature = root.Get();
    raster_desc.VS = {vs.data(), vs.size()};
    raster_desc.PS = {ps.data(), ps.size()};
    raster_desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    raster_desc.SampleMask = UINT(-1);
    raster_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    raster_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    raster_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
    raster_desc.NumRenderTargets = 1;
    raster_desc.RTVFormats[0] = DXGI_FORMAT_R32_UINT;
    raster_desc.SampleDesc = {1, 0};
    CHECK_HR(device->CreateGraphicsPipelineState(&raster_desc, IID_PPV_ARGS(&raster)));

    ComPtr<ID3D12CommandQueue> queue;
    auto const queue_desc = D3D12_COMMAND_QUEUE_DESC{D3D12_COMMAND_LIST_TYPE_DIRECT, 0, D3D12_COMMAND_QUEUE_FLAG_NONE, 0};
    CHECK_HR(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
    ComPtr<ID3D12CommandAllocator> allocator;
    CHECK_HR(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
    ComPtr<ID3D12GraphicsCommandList4> list;
    CHECK_HR(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)));

    // the scene
    auto state = 1u;
    auto const random = [&]
    {
        state = state * 747796405u + 2891336453u;
        return float(state >> 8) / 16777216.f;
    };
    auto corners = std::vector<float>();
    for (UINT t = 0; t < triangle_count; ++t)
    {
        float const x = 0.8f * random(), y = random(), z = 0.8f * random();
        for (float const c : {x, y, z, x + 0.2f, y, z, x, y, z + 0.2f})
            corners.push_back(c);
    }
    auto keep = std::vector<ComPtr<ID3D12Resource>>();
    auto const vertices = upload(device.Get(), corners);
    auto geometry = D3D12_RAYTRACING_GEOMETRY_DESC{};
    geometry.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
    geometry.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
    geometry.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
    geometry.Triangles.VertexCount = 3 * triangle_count;
    geometry.Triangles.VertexBuffer = {vertices->GetGPUVirtualAddress(), 12};
    auto inputs = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS{};
    inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    inputs.NumDescs = 1;
    inputs.pGeometryDescs = &geometry;
    auto const blas = build(device.Get(), list.Get(), inputs, keep);
    auto placed = std::vector<D3D12_RAYTRACING_INSTANCE_DESC>(instance_count);
    for (UINT i = 0; i < instance_count; ++i)
    {
        placed[i].Transform[0][0] = placed[i].Transform[1][1] = placed[i].Transform[2][2] = 1.f;
        placed[i].Transform[0][3] = float(i) / float(instance_count);
        placed[i].InstanceMask = 0xFF;
        placed[i].AccelerationStructure = blas->GetGPUVirtualAddress();
    }
    auto const instances = upload(device.Get(), placed);
    inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    inputs.NumDescs = instance_count;
    inputs.InstanceDescs = instances->GetGPUVirtualAddress();
    auto const tlas = build(device.Get(), list.Get(), inputs, keep);

    // the rays from the compute shader
    struct
    {
        UINT rays;
        UINT trace;
        UINT first;
    } const constants = {rays, has("--never") ? 0u : 1u, 0};
    auto const answers = buffer(device.Get(), side * side * 4, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON);
    list->SetPipelineState(compute.Get());
    list->SetComputeRootSignature(root.Get());
    list->SetComputeRootShaderResourceView(0, tlas->GetGPUVirtualAddress());
    list->SetComputeRootUnorderedAccessView(1, answers->GetGPUVirtualAddress());
    list->SetComputeRoot32BitConstants(2, 3, &constants, 0);
    list->Dispatch((rays + 63) / 64, 1, 1);
    to_copy_source(list.Get(), answers.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

    // and from the vertex or the pixel shader
    auto const props = D3D12_HEAP_PROPERTIES{D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
    auto const target_desc = D3D12_RESOURCE_DESC{D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, side, side, 1, 1, DXGI_FORMAT_R32_UINT, {1, 0}, D3D12_TEXTURE_LAYOUT_UNKNOWN,
                                                 D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
    auto const clear = D3D12_CLEAR_VALUE{DXGI_FORMAT_R32_UINT, {{0, 0, 0, 0}}};
    ComPtr<ID3D12Resource> target;
    CHECK_HR(device->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &target_desc, D3D12_RESOURCE_STATE_RENDER_TARGET, &clear, IID_PPV_ARGS(&target)));
    auto const heap_desc = D3D12_DESCRIPTOR_HEAP_DESC{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    ComPtr<ID3D12DescriptorHeap> heap;
    CHECK_HR(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)));
    auto const rtv = heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(target.Get(), nullptr, rtv);
    list->ClearRenderTargetView(rtv, clear.Color, 0, nullptr);
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    auto const viewport = D3D12_VIEWPORT{0, 0, float(side), float(side), 0, 1};
    auto const scissor = D3D12_RECT{0, 0, LONG(side), LONG(side)};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->SetPipelineState(raster.Get());
    list->SetGraphicsRootSignature(root.Get());
    list->SetGraphicsRootShaderResourceView(0, tlas->GetGPUVirtualAddress());
    list->SetGraphicsRoot32BitConstants(2, 3, &constants, 0);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_POINTLIST);
    auto const batch = number("--batch", rays);
    for (UINT first = 0; first < rays; first += batch)
    {
        if (first > 0)
        {
            // there and back, which waits for the draw before
            to_copy_source(list.Get(), target.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET);
            auto back = D3D12_RESOURCE_BARRIER{};
            back.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            back.Transition = {target.Get(), 0, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET};
            list->ResourceBarrier(1, &back);
        }
        list->SetGraphicsRoot32BitConstant(2, first, 2);
        list->DrawInstanced(rays - first < batch ? rays - first : batch, 1, 0, 0);
    }
    to_copy_source(list.Get(), target.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET);

    // the compute shader's answers, then the target's rows, 64 uints each, the 256 bytes a copied row must span
    auto const readback = buffer(device.Get(), 2 * side * side * 4, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    list->CopyBufferRegion(readback.Get(), 0, answers.Get(), 0, side * side * 4);
    auto to = D3D12_TEXTURE_COPY_LOCATION{readback.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
    to.PlacedFootprint = {side * side * 4, {DXGI_FORMAT_R32_UINT, side, side, 1, side * 4}};
    auto const from = D3D12_TEXTURE_COPY_LOCATION{target.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
    list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    CHECK_HR(list->Close());

    ComPtr<ID3D12Fence> fence;
    CHECK_HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);
    queue->Signal(fence.Get(), 1);
    auto const event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    fence->SetEventOnCompletion(1, event);
    auto const waited = WaitForSingleObject(event, 10'000);
    if (auto const removed = device->GetDeviceRemovedReason(); removed != S_OK || waited != WAIT_OBJECT_0)
    {
        std::printf("HUNG: device removed (0x%08lX) | %s\n", static_cast<unsigned long>(removed), label.c_str());
        return 1;
    }
    if (has("--debug"))
    {
        ComPtr<ID3D12InfoQueue> messages;
        CHECK_HR(device.As(&messages));
        std::printf("the debug layer has %u messages\n", unsigned(messages->GetNumStoredMessages()));
        for (UINT64 i = 0; i < messages->GetNumStoredMessages(); ++i)
        {
            SIZE_T size = 0;
            messages->GetMessage(i, nullptr, &size);
            auto bytes = std::vector<char>(size);
            auto* const m = reinterpret_cast<D3D12_MESSAGE*>(bytes.data());
            messages->GetMessage(i, m, &size);
            std::printf("  %s\n", m->pDescription);
        }
    }
    std::uint32_t const* got = nullptr;
    CHECK_HR(readback->Map(0, nullptr, const_cast<void**>(reinterpret_cast<void const**>(&got))));
    UINT hits = 0, lost = 0, invented = 0, unanswered = 0;
    for (UINT i = 0; i < rays; ++i)
    {
        auto const right = got[i];
        auto const other = got[side * side + i];
        hits += right == 1;
        lost += right == 1 && other == 2;
        invented += right == 2 && other == 1;
        unanswered += other != 1 && other != 2;
    }
    auto const agree = lost + invented + unanswered == 0;
    std::printf("%s: %u of %u rays hit, the %s shader loses %u of them, invents %u and leaves %u unanswered | %s\n", agree ? "right" : "WRONG", hits, rays,
                pixel ? "pixel" : "vertex", lost, invented, unanswered, label.c_str());
    return agree ? 0 : 2;
}
