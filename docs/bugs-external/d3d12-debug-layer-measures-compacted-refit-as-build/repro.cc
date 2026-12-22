// The D3D12 debug layer reports an in-place update of a compacted bottom-level structure as writing past its buffer.
// It holds the update against a fresh build's size, where the DXR spec asks for the size of the update's source.
//
// On every adapter, WARP included: build with ALLOW_UPDATE and ALLOW_COMPACTION, copy compacted, update the copy in place.
// The two controls update the same copy in a buffer of the build's size, and the structure nothing compacted.
// A third control records a fresh build into the copy's buffer, which every working layer reports; it is never submitted.
// Runs on the system's D3D12 runtime, or on the Agility SDK's in the directory its one argument names.
// Exits 1 where only the first row of some adapter raises the error, 0 where none does, 2 when inconclusive.

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dxguid.lib")
#pragma comment(lib, "version.lib")

using Microsoft::WRL::ComPtr;

static bool g_reproduced = false;
static bool g_inconclusive = false;
static ComPtr<ID3D12DeviceFactory> g_agility; // null on the system's runtime

#define OK(e)                                                             \
    do                                                                    \
    {                                                                     \
        HRESULT const hr_ = (e);                                          \
        if (FAILED(hr_))                                                  \
        {                                                                 \
            printf("  failed 0x%08lX: %s\n", (unsigned long)hr_, #e);     \
            g_inconclusive = true;                                        \
            return;                                                       \
        }                                                                 \
    } while (0)

static ComPtr<ID3D12Resource> buffer(ID3D12Device* device, UINT64 size, D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state, D3D12_RESOURCE_FLAGS flags)
{
    auto heap = D3D12_HEAP_PROPERTIES{};
    heap.Type = type;
    auto desc = D3D12_RESOURCE_DESC{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = flags;
    ComPtr<ID3D12Resource> out;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&out))))
        g_inconclusive = true;
    return out;
}

static void run(IDXGIAdapter1* adapter, UINT triangles)
{
    ComPtr<ID3D12Device5> device;
    OK(g_agility ? g_agility->CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device))
                 : D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)));
    auto options = D3D12_FEATURE_DATA_D3D12_OPTIONS5{};
    OK(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options, sizeof(options)));
    if (options.RaytracingTier == D3D12_RAYTRACING_TIER_NOT_SUPPORTED)
    {
        printf("  no ray tracing, skipped\n");
        return;
    }
    ComPtr<ID3D12InfoQueue> messages;
    OK(device.As(&messages));
    ComPtr<ID3D12CommandQueue> queue;
    auto const queue_desc = D3D12_COMMAND_QUEUE_DESC{};
    OK(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
    ComPtr<ID3D12CommandAllocator> allocator;
    OK(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
    ComPtr<ID3D12GraphicsCommandList4> list;
    OK(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)));
    ComPtr<ID3D12Fence> fence;
    OK(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    auto submitted = UINT64(0);
    auto const submit = [&]() -> HRESULT
    {
        if (auto const hr = list->Close(); FAILED(hr))
            return hr;
        ID3D12CommandList* lists[] = {list.Get()};
        queue->ExecuteCommandLists(1, lists);
        queue->Signal(fence.Get(), ++submitted);
        fence->SetEventOnCompletion(submitted, nullptr);
        allocator->Reset();
        list->Reset(allocator.Get(), nullptr);
        return device->GetDeviceRemovedReason();
    };
    auto const order = [&]
    {
        auto barrier = D3D12_RESOURCE_BARRIER{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        list->ResourceBarrier(1, &barrier);
    };

    auto const vertices = buffer(device.Get(), triangles * 36ull, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_RESOURCE_FLAG_NONE);
    float* mapped = nullptr;
    OK(vertices->Map(0, nullptr, (void**)&mapped));
    for (UINT t = 0; t < triangles; ++t)
    {
        auto const x = float(t % 64);
        auto const y = float(t / 64);
        float const corners[] = {x, y, 0, x + 1, y, 0, x, y + 1, 0};
        memcpy(mapped + 9 * t, corners, sizeof(corners));
    }
    vertices->Unmap(0, nullptr);

    auto geometry = D3D12_RAYTRACING_GEOMETRY_DESC{};
    geometry.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
    geometry.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
    geometry.Triangles.VertexBuffer = {vertices->GetGPUVirtualAddress(), 12};
    geometry.Triangles.VertexCount = triangles * 3;
    geometry.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
    auto build = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC{};
    build.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    build.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    build.Inputs.NumDescs = 1;
    build.Inputs.pGeometryDescs = &geometry;
    build.Inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE
                       | D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION;
    auto sizes = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO{};
    device->GetRaytracingAccelerationStructurePrebuildInfo(&build.Inputs, &sizes);

    auto const uav = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    auto const structure = D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE;
    auto const source = buffer(device.Get(), sizes.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, structure, uav);
    auto const scratch_size = sizes.ScratchDataSizeInBytes + sizes.UpdateScratchDataSizeInBytes + 256;
    auto const scratch = buffer(device.Get(), scratch_size, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, uav);
    auto const size = buffer(device.Get(), 8, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, uav);
    auto const read = buffer(device.Get(), 8, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_FLAG_NONE);
    build.DestAccelerationStructureData = source->GetGPUVirtualAddress();
    build.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
    auto const query = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC{
        size->GetGPUVirtualAddress(), D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE};
    list->BuildRaytracingAccelerationStructure(&build, 1, &query);
    order();
    auto to_copy = D3D12_RESOURCE_BARRIER{};
    to_copy.Transition = {size.Get(), 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE};
    list->ResourceBarrier(1, &to_copy);
    list->CopyResource(read.Get(), size.Get());
    OK(submit());
    UINT64* got = nullptr;
    OK(read->Map(0, nullptr, (void**)&got));
    auto const compacted = *got;
    read->Unmap(0, nullptr);
    printf("  %u triangles: a build asks %llu bytes, its compacted copy %llu\n", triangles, sizes.ResultDataMaxSizeInBytes, compacted);

    auto const reports = [&]
    {
        auto errors = 0;
        for (UINT64 i = 0; i < messages->GetNumStoredMessages(); ++i)
        {
            auto length = SIZE_T(0);
            messages->GetMessage(i, nullptr, &length);
            auto storage = std::vector<char>(length);
            auto* const message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
            messages->GetMessage(i, message, &length);
            errors += message->ID == D3D12_MESSAGE_ID_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INVALID;
        }
        return errors;
    };
    auto const update_in_place = [&](char const* name, ID3D12Resource* target, bool is_copy)
    {
        if (is_copy)
        {
            list->CopyRaytracingAccelerationStructure(target->GetGPUVirtualAddress(), source->GetGPUVirtualAddress(),
                                                      D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_COMPACT);
            order();
        }
        messages->ClearStoredMessages();
        auto update = build;
        update.Inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
        update.DestAccelerationStructureData = target->GetGPUVirtualAddress();
        update.SourceAccelerationStructureData = target->GetGPUVirtualAddress();
        list->BuildRaytracingAccelerationStructure(&update, 0, nullptr);
        order();
        auto const removed = FAILED(submit());
        auto const errors = reports();
        printf("    %-38s %7llu bytes  %s%s\n", name, target->GetDesc().Width, errors > 0 ? "reported past the end" : "ok",
               removed ? ", DEVICE REMOVED" : "");
        g_inconclusive = g_inconclusive || removed;
        return errors > 0;
    };
    auto const exact = buffer(device.Get(), compacted, D3D12_HEAP_TYPE_DEFAULT, structure, uav);
    auto const roomy = buffer(device.Get(), sizes.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, structure, uav);
    auto const is_reported = update_in_place("compacted, its own size", exact.Get(), true);
    auto const is_roomy_reported = update_in_place("compacted, in a build's size", roomy.Get(), true);
    auto const is_source_reported = update_in_place("not compacted", source.Get(), false);

    // the list is closed and dropped, so the GPU never runs the build that would write past the buffer
    auto is_layer_blind = false;
    if (compacted < sizes.ResultDataMaxSizeInBytes)
    {
        messages->ClearStoredMessages();
        auto fresh = build;
        fresh.DestAccelerationStructureData = exact->GetGPUVirtualAddress();
        list->BuildRaytracingAccelerationStructure(&fresh, 0, nullptr);
        is_layer_blind = reports() == 0;
        list->Close();
        printf("    %-38s %7llu bytes  %s\n", "a fresh build, never submitted", compacted,
               is_layer_blind ? "NOT REPORTED" : "reported past the end, rightly");
    }

    if (is_roomy_reported || is_source_reported || is_layer_blind)
        g_inconclusive = true;
    else if (is_reported)
        g_reproduced = true;
}

// The Agility SDK's device factory out of `directory`, at the version its D3D12Core.dll exports.
static bool load_agility(std::string directory)
{
    if (directory.back() != '/' && directory.back() != '\\')
        directory += '\\';
    auto const core = LoadLibraryExA((directory + "D3D12Core.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    auto const* const version = core ? reinterpret_cast<UINT const*>(GetProcAddress(core, "D3D12SDKVersion")) : nullptr;
    ComPtr<ID3D12SDKConfiguration1> configuration;
    return version != nullptr && SUCCEEDED(D3D12GetInterface(CLSID_D3D12SDKConfiguration, IID_PPV_ARGS(&configuration)))
        && SUCCEEDED(configuration->CreateDeviceFactory(*version, directory.c_str(), IID_PPV_ARGS(&g_agility)));
}

static void print_layer_version()
{
    wchar_t path[MAX_PATH] = {};
    auto const layer = GetModuleHandleW(L"d3d12SDKLayers.dll");
    if (layer == nullptr || GetModuleFileNameW(layer, path, MAX_PATH) == 0)
        return;
    auto data = std::vector<char>(GetFileVersionInfoSizeW(path, nullptr));
    char const* version = nullptr;
    auto size = UINT(0);
    if (!data.empty() && GetFileVersionInfoW(path, 0, (DWORD)data.size(), data.data())
        && VerQueryValueA(data.data(), "\\StringFileInfo\\040904B0\\FileVersion", (void**)&version, &size))
        printf("debug layer %s\n", version);
}

int main(int argc, char** argv)
{
    if (argc > 1 && !load_agility(argv[1]))
    {
        printf("no Agility SDK runtime loaded from %s\n", argv[1]);
        return 2;
    }
    ComPtr<ID3D12Debug> debug;
    if (FAILED(g_agility ? g_agility->GetConfigurationInterface(CLSID_D3D12Debug, IID_PPV_ARGS(&debug))
                         : D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))
    {
        printf("no D3D12 debug layer: install the Graphics Tools feature\n");
        return 2;
    }
    debug->EnableDebugLayer();
    print_layer_version();
    ComPtr<IDXGIFactory6> factory;
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))))
        return 2;
    auto seen = std::vector<LUID>();
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) == S_OK; ++i)
    {
        auto desc = DXGI_ADAPTER_DESC1{};
        adapter->GetDesc1(&desc);
        auto is_seen = false;
        for (auto const& luid : seen)
            is_seen = is_seen || memcmp(&luid, &desc.AdapterLuid, sizeof(LUID)) == 0;
        if (is_seen)
            continue;
        seen.push_back(desc.AdapterLuid);
        auto version = LARGE_INTEGER{};
        adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &version);
        printf("%ls, driver %u.%u.%u.%u\n", desc.Description, HIWORD(version.HighPart), LOWORD(version.HighPart),
               HIWORD(version.LowPart), LOWORD(version.LowPart));
        run(adapter.Get(), 2);
        run(adapter.Get(), 1000);
        fflush(stdout);
    }
    return g_inconclusive ? 2 : g_reproduced ? 1 : 0;
}
