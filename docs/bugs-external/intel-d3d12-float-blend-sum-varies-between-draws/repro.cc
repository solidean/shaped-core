// Draws the same overlapping quads several times, summed by a One + One blend, and compares the images.
//
// Standalone: D3D12, DXGI and the C++ standard library, nothing else.
// The shaders are DXIL that run.py compiled with the Windows SDK's dxc.
//
//     repro.exe <vs.cso> <ps.cso> [--warp | --adapter NAME] [--f32] [--max | --overwrite] [--split]
//               [--quads N] [--draws K]
//
// Every draw is the same draw into a target cleared to zero: the same pipeline, the same quads, in one command list.
// D3D12 blends primitives in their order, within a draw and across draws, so every image must come back the same.
//
// --warp       runs on WARP, in place of the high-performance adapter
// --adapter    runs on the first adapter whose name contains NAME
// --f32        blends into R32G32B32A32_FLOAT, in place of R16G16B16A16_FLOAT
// --max        blends with MAX, in place of ADD: the same result in any order
// --overwrite  blends nothing: a texel holds the last quad drawn over it
// --split      draws each quad with a draw call of its own, in place of all in one
// --quads      the quads drawn (512)
// --draws      the draws compared (16)
//
// Prints one line: how many draws differ from the first, in how many texels at most, by how many ULPs at most.
// Exit codes: 0 every image is the same, 1 one differs, 2 setup failed.

#define NOMINMAX
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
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
constexpr UINT size = 256;

#define CHECK_HR(expr)                                                                                                 \
    do                                                                                                                 \
    {                                                                                                                  \
        if (HRESULT hr_ = (expr); FAILED(hr_))                                                                         \
        {                                                                                                              \
            std::printf("FAILED %s: 0x%08lx\n", #expr, static_cast<unsigned long>(hr_));                              \
            return 2;                                                                                                  \
        }                                                                                                              \
    } while (false)

std::vector<char> read_file(char const* path)
{
    auto f = std::ifstream(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

D3D12_RESOURCE_BARRIER transition(ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
    auto b = D3D12_RESOURCE_BARRIER{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r;
    b.Transition.StateBefore = from;
    b.Transition.StateAfter = to;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    return b;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 3)
    {
        std::printf("usage: repro.exe <vs.cso> <ps.cso> [--warp | --adapter NAME] [--f32] [--max | --overwrite] [--split] [--quads N] [--draws K]\n");
        return 2;
    }
    auto const vs = read_file(argv[1]);
    auto const ps = read_file(argv[2]);
    auto warp = false;
    auto f32 = false;
    auto blend_max = false;
    auto split = false;
    auto overwrite = false;
    auto quads = 512u;
    auto draws = 16u;
    auto adapter_name = std::wstring{};
    for (auto i = 3; i < argc; ++i)
    {
        if (std::strcmp(argv[i], "--warp") == 0)
            warp = true;
        else if (std::strcmp(argv[i], "--f32") == 0)
            f32 = true;
        else if (std::strcmp(argv[i], "--max") == 0)
            blend_max = true;
        else if (std::strcmp(argv[i], "--overwrite") == 0)
            overwrite = true;
        else if (std::strcmp(argv[i], "--split") == 0)
            split = true;
        else if (std::strcmp(argv[i], "--quads") == 0 && i + 1 < argc)
            quads = static_cast<unsigned>(std::atoi(argv[++i]));
        else if (std::strcmp(argv[i], "--adapter") == 0 && i + 1 < argc)
        {
            auto const* name = argv[++i];
            adapter_name.assign(name, name + std::strlen(name));
        }
        else if (std::strcmp(argv[i], "--draws") == 0 && i + 1 < argc)
            draws = static_cast<unsigned>(std::atoi(argv[++i]));
    }
    if (vs.empty() || ps.empty() || draws < 2)
    {
        std::printf("could not read the shaders, or fewer than two draws\n");
        return 2;
    }
    auto const format = f32 ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT;
    auto const texel_bytes = f32 ? 16u : 8u;
    auto const row_pitch = size * texel_bytes; // a multiple of 256 at this size
    auto const image_bytes = UINT64(row_pitch) * size;

    ComPtr<IDXGIFactory6> factory;
    CHECK_HR(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIAdapter1> adapter;
    if (warp)
        CHECK_HR(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
    else if (adapter_name.empty())
        CHECK_HR(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)));
    else
        for (auto i = 0u; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i)
        {
            auto candidate = DXGI_ADAPTER_DESC1{};
            adapter->GetDesc1(&candidate);
            if (std::wstring(candidate.Description).find(adapter_name) != std::wstring::npos)
                break;
            adapter.Reset();
        }
    if (!adapter)
    {
        std::printf("no adapter named like that\n");
        return 2;
    }
    auto desc = DXGI_ADAPTER_DESC1{};
    adapter->GetDesc1(&desc);

    ComPtr<ID3D12Device> device;
    CHECK_HR(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));

    // one root constant, the first quad's index: the vertex shader makes the quads from it and SV_VertexID
    auto parameter = D3D12_ROOT_PARAMETER{};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameter.Constants.Num32BitValues = 1;
    parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
    auto root_desc = D3D12_ROOT_SIGNATURE_DESC{};
    root_desc.NumParameters = 1;
    root_desc.pParameters = &parameter;
    ComPtr<ID3DBlob> serialized;
    ComPtr<ID3DBlob> error;
    CHECK_HR(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &error));
    ComPtr<ID3D12RootSignature> root;
    CHECK_HR(device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                         IID_PPV_ARGS(&root)));

    auto pso_desc = D3D12_GRAPHICS_PIPELINE_STATE_DESC{};
    pso_desc.pRootSignature = root.Get();
    pso_desc.VS = {vs.data(), vs.size()};
    pso_desc.PS = {ps.data(), ps.size()};
    auto& blend = pso_desc.BlendState.RenderTarget[0];
    blend.BlendEnable = overwrite ? FALSE : TRUE;
    blend.SrcBlend = D3D12_BLEND_ONE;
    blend.DestBlend = D3D12_BLEND_ONE;
    blend.BlendOp = blend_max ? D3D12_BLEND_OP_MAX : D3D12_BLEND_OP_ADD;
    blend.SrcBlendAlpha = D3D12_BLEND_ONE;
    blend.DestBlendAlpha = D3D12_BLEND_ONE;
    blend.BlendOpAlpha = blend_max ? D3D12_BLEND_OP_MAX : D3D12_BLEND_OP_ADD;
    blend.LogicOp = D3D12_LOGIC_OP_NOOP;
    blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pso_desc.SampleMask = UINT_MAX;
    pso_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso_desc.RasterizerState.DepthClipEnable = TRUE;
    pso_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso_desc.NumRenderTargets = 1;
    pso_desc.RTVFormats[0] = format;
    pso_desc.SampleDesc.Count = 1;
    ComPtr<ID3D12PipelineState> pso;
    CHECK_HR(device->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&pso)));

    auto default_heap = D3D12_HEAP_PROPERTIES{};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    auto readback_heap = D3D12_HEAP_PROPERTIES{};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;

    auto target_desc = D3D12_RESOURCE_DESC{};
    target_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    target_desc.Width = size;
    target_desc.Height = size;
    target_desc.DepthOrArraySize = 1;
    target_desc.MipLevels = 1;
    target_desc.Format = format;
    target_desc.SampleDesc.Count = 1;
    target_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    auto clear = D3D12_CLEAR_VALUE{};
    clear.Format = format;
    ComPtr<ID3D12Resource> target;
    CHECK_HR(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &target_desc,
                                             D3D12_RESOURCE_STATE_RENDER_TARGET, &clear, IID_PPV_ARGS(&target)));

    auto readback_desc = D3D12_RESOURCE_DESC{};
    readback_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    readback_desc.Width = image_bytes * draws;
    readback_desc.Height = 1;
    readback_desc.DepthOrArraySize = 1;
    readback_desc.MipLevels = 1;
    readback_desc.SampleDesc.Count = 1;
    readback_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> readback;
    CHECK_HR(device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &readback_desc,
                                             D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)));

    auto rtv_heap_desc = D3D12_DESCRIPTOR_HEAP_DESC{};
    rtv_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtv_heap_desc.NumDescriptors = 1;
    ComPtr<ID3D12DescriptorHeap> rtv_heap;
    CHECK_HR(device->CreateDescriptorHeap(&rtv_heap_desc, IID_PPV_ARGS(&rtv_heap)));
    auto const rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(target.Get(), nullptr, rtv);

    auto queue_desc = D3D12_COMMAND_QUEUE_DESC{};
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ComPtr<ID3D12CommandQueue> queue;
    CHECK_HR(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
    ComPtr<ID3D12CommandAllocator> allocator;
    CHECK_HR(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
    ComPtr<ID3D12GraphicsCommandList> list;
    CHECK_HR(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), pso.Get(),
                                       IID_PPV_ARGS(&list)));

    auto viewport = D3D12_VIEWPORT{0.0f, 0.0f, float(size), float(size), 0.0f, 1.0f};
    auto scissor = D3D12_RECT{0, 0, LONG(size), LONG(size)};
    float const zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    for (auto d = 0u; d < draws; ++d)
    {
        list->ClearRenderTargetView(rtv, zero, 0, nullptr);
        list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        list->SetGraphicsRootSignature(root.Get());
        list->SetPipelineState(pso.Get());
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        list->RSSetViewports(1, &viewport);
        list->RSSetScissorRects(1, &scissor);
        if (split)
            for (auto q = 0u; q < quads; ++q)
            {
                list->SetGraphicsRoot32BitConstant(0, q, 0);
                list->DrawInstanced(6, 1, 0, 0);
            }
        else
        {
            list->SetGraphicsRoot32BitConstant(0, 0, 0);
            list->DrawInstanced(quads * 6, 1, 0, 0);
        }

        auto to_copy = transition(target.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        list->ResourceBarrier(1, &to_copy);
        auto source = D3D12_TEXTURE_COPY_LOCATION{};
        source.pResource = target.Get();
        source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        auto dest = D3D12_TEXTURE_COPY_LOCATION{};
        dest.pResource = readback.Get();
        dest.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dest.PlacedFootprint.Offset = image_bytes * d;
        dest.PlacedFootprint.Footprint = {format, size, size, 1, row_pitch};
        list->CopyTextureRegion(&dest, 0, 0, 0, &source, nullptr);
        auto to_target = transition(target.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        list->ResourceBarrier(1, &to_target);
    }
    CHECK_HR(list->Close());
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);

    ComPtr<ID3D12Fence> fence;
    CHECK_HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    CHECK_HR(queue->Signal(fence.Get(), 1));
    auto const event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    CHECK_HR(fence->SetEventOnCompletion(1, event));
    if (WaitForSingleObject(event, 30000) != WAIT_OBJECT_0)
    {
        std::printf("the draws did not finish within 30 s\n");
        return 2;
    }
    CloseHandle(event);

    void* mapped = nullptr;
    CHECK_HR(readback->Map(0, nullptr, &mapped));
    auto const* bytes = static_cast<unsigned char const*>(mapped);
    auto differing_draws = 0u;
    auto most_texels = 0u;
    auto drawn_texels = 0u;
    for (auto t = 0u; t < size * size; ++t)
    {
        auto const* texel = bytes + UINT64(t) * texel_bytes;
        drawn_texels += std::any_of(texel, texel + texel_bytes, [](unsigned char b) { return b != 0; }) ? 1u : 0u;
    }
    // a component's bits as a count of representable values from zero, so that a difference is in ULPs
    // (every value here is zero or positive)
    auto const component = [&](UINT64 offset) -> std::int64_t
    {
        if (f32)
        {
            auto u = std::uint32_t{};
            std::memcpy(&u, bytes + offset, sizeof(u));
            return u;
        }
        auto u = std::uint16_t{};
        std::memcpy(&u, bytes + offset, sizeof(u));
        return u;
    };
    auto const component_bytes = texel_bytes / 4;
    auto most_ulps = std::int64_t{0};
    for (auto d = 1u; d < draws; ++d)
    {
        auto texels = 0u;
        for (auto t = 0u; t < size * size; ++t)
        {
            auto const offset = UINT64(t) * texel_bytes;
            texels += std::memcmp(bytes + offset, bytes + image_bytes * d + offset, texel_bytes) != 0 ? 1u : 0u;
            for (auto c = 0u; c < 4; ++c)
            {
                auto const at = offset + c * component_bytes;
                auto const ulps = component(at) - component(image_bytes * d + at);
                most_ulps = std::max(most_ulps, ulps < 0 ? -ulps : ulps);
            }
        }
        differing_draws += texels > 0 ? 1u : 0u;
        most_texels = std::max(most_texels, texels);
    }
    readback->Unmap(0, nullptr);

    std::printf("%u of %u draws differ from the first, at most %u of %u drawn texels, by up to %lld ULPs | %ls\n",
                differing_draws, draws - 1, most_texels, drawn_texels, static_cast<long long>(most_ulps),
                desc.Description);
    return differing_draws == 0 ? 0 : 1;
}
