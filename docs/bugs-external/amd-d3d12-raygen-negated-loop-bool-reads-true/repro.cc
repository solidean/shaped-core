// A raygen that reads `not reachable` for a bool its loop carries, in a ray-tracing pipeline whose closest hit traces a ray of its own.
// Each of four rays hits the one triangle, whose hit says the segment after it is reachable, and the ray back escapes;
// the raygen then stores 50 where it reads `not reachable` as false, and 100 where it reads it as true.
//
// Standalone: D3D12 and DXGI from the Windows SDK, plus the C++ standard library; the containers come from shader.sgl.
// The libraries export the raygen `rg`, the miss `ms` and the closest hit `ch`; u1 is the four words written, t0 the scene.
//
// usage: repro.exe <library.dxil>... (--adapter <substring of its name> | --adapter-index <n> | --warp)
// `--adapter-index` counts DXGI's adapters from 0, as EnumAdapters1 does.
// Prints the four words, the adapter and its user-mode driver version.
// Exits 0 when all four are 50, 1 when not, 2 when the launch could not run, and 3 when no adapter matched.

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")

using Microsoft::WRL::ComPtr;

namespace
{
#define CHECK_HR(expr)                                                                   \
    do                                                                                   \
    {                                                                                    \
        if (HRESULT hr_ = (expr); FAILED(hr_))                                           \
        {                                                                                \
            std::printf("FAILED %s: 0x%08lx\n", #expr, static_cast<unsigned long>(hr_)); \
            std::exit(2);                                                                \
        }                                                                                \
    } while (false)

constexpr UINT count = 4;
int const inputs[count] = {};

// one triangle at z = 0 in front of every ray that starts at z < 0 and looks along +z
float const triangle[] = {-1.0f, -1.0f, 0.0f, 40.0f, -1.0f, 0.0f, -1.0f, 40.0f, 0.0f};

ComPtr<ID3D12Device5> device;
ComPtr<ID3D12CommandQueue> queue;
ComPtr<ID3D12Fence> fence;
UINT64 fence_value = 0;
std::vector<ComPtr<ID3D12Resource>> keep;
std::vector<ComPtr<ID3D12CommandAllocator>> allocators;

ID3D12Resource* buffer(UINT64 size, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state)
{
    auto const props = D3D12_HEAP_PROPERTIES{.Type = heap};
    auto d = D3D12_RESOURCE_DESC{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = size;
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    d.Flags = flags;
    ComPtr<ID3D12Resource> r;
    CHECK_HR(device->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&r)));
    keep.push_back(r);
    return r.Get();
}

ID3D12Resource* upload(void const* data, UINT64 size)
{
    auto* const r = buffer(size, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
    void* p = nullptr;
    CHECK_HR(r->Map(0, nullptr, &p));
    std::memcpy(p, data, size);
    r->Unmap(0, nullptr);
    return r;
}

ComPtr<ID3D12GraphicsCommandList4> new_list()
{
    ComPtr<ID3D12CommandAllocator> allocator;
    CHECK_HR(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
    ComPtr<ID3D12GraphicsCommandList4> list;
    CHECK_HR(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)));
    allocators.push_back(allocator);
    return list;
}

void submit_and_wait(ID3D12GraphicsCommandList4* list)
{
    CHECK_HR(list->Close());
    ID3D12CommandList* const lists[] = {list};
    queue->ExecuteCommandLists(1, lists);
    CHECK_HR(queue->Signal(fence.Get(), ++fence_value));
    CHECK_HR(fence->SetEventOnCompletion(fence_value, nullptr));
}

ID3D12Resource* build(ID3D12GraphicsCommandList4* list, D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS const& in)
{
    auto info = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO{};
    device->GetRaytracingAccelerationStructurePrebuildInfo(&in, &info);
    auto const uav = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    auto* const result = buffer(info.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, uav,
                                D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
    auto* const scratch = buffer(info.ScratchDataSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, uav, D3D12_RESOURCE_STATE_COMMON);
    auto desc = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC{};
    desc.Inputs = in;
    desc.DestAccelerationStructureData = result->GetGPUVirtualAddress();
    desc.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
    list->BuildRaytracingAccelerationStructure(&desc, 0, nullptr);
    auto barrier = D3D12_RESOURCE_BARRIER{.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV};
    barrier.UAV.pResource = result;
    list->ResourceBarrier(1, &barrier);
    return result;
}

D3D12_GPU_VIRTUAL_ADDRESS build_scene()
{
    auto const list = new_list();
    auto* const vertices = upload(triangle, sizeof(triangle));
    auto geometry = D3D12_RAYTRACING_GEOMETRY_DESC{};
    geometry.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
    geometry.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
    geometry.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
    geometry.Triangles.VertexCount = 3;
    geometry.Triangles.VertexBuffer = {.StartAddress = vertices->GetGPUVirtualAddress(), .StrideInBytes = 12};
    auto blas_inputs = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS{};
    blas_inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    blas_inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    blas_inputs.NumDescs = 1;
    blas_inputs.pGeometryDescs = &geometry;
    auto* const blas = build(list.Get(), blas_inputs);
    auto instance = D3D12_RAYTRACING_INSTANCE_DESC{};
    instance.Transform[0][0] = instance.Transform[1][1] = instance.Transform[2][2] = 1.0f;
    instance.InstanceMask = 0xff;
    instance.AccelerationStructure = blas->GetGPUVirtualAddress();
    auto* const instances = upload(&instance, sizeof(instance));
    auto tlas_inputs = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS{};
    tlas_inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    tlas_inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    tlas_inputs.NumDescs = 1;
    tlas_inputs.InstanceDescs = instances->GetGPUVirtualAddress();
    auto const tlas = build(list.Get(), tlas_inputs)->GetGPUVirtualAddress();
    submit_and_wait(list.Get());
    return tlas;
}

bool pick_adapter(char const* wanted, int index, bool warp, ComPtr<IDXGIAdapter1>& out, std::wstring& name)
{
    ComPtr<IDXGIFactory6> factory;
    CHECK_HR(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
    if (warp)
    {
        CHECK_HR(factory->EnumWarpAdapter(IID_PPV_ARGS(&out)));
        auto d = DXGI_ADAPTER_DESC1{};
        out->GetDesc1(&d);
        name = d.Description;
        return true;
    }
    auto const w = wanted ? std::wstring(wanted, wanted + std::strlen(wanted)) : std::wstring();
    ComPtr<IDXGIAdapter1> a;
    for (UINT i = 0; factory->EnumAdapters1(i, a.ReleaseAndGetAddressOf()) != DXGI_ERROR_NOT_FOUND; ++i)
    {
        auto d = DXGI_ADAPTER_DESC1{};
        a->GetDesc1(&d);
        if (wanted ? std::wcsstr(d.Description, w.c_str()) != nullptr : int(i) == index)
        {
            out = a;
            name = d.Description;
            return true;
        }
    }
    return false;
}
} // namespace

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::vector<char const*> paths;
    char const* wanted = nullptr;
    auto index = -1;
    auto warp = false;
    for (int i = 1; i < argc; ++i)
        if (!std::strcmp(argv[i], "--adapter") && i + 1 < argc)
            wanted = argv[++i];
        else if (!std::strcmp(argv[i], "--adapter-index") && i + 1 < argc)
            index = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--warp"))
            warp = true;
        else
            paths.push_back(argv[i]);
    if (paths.empty() || (!wanted && index < 0 && !warp))
        return std::printf("usage: repro.exe <library.dxil>... (--adapter <substring> | --adapter-index <n> | --warp)\n"), 2;
    std::vector<std::vector<char>> libraries;
    for (auto const* const path : paths)
    {
        std::ifstream file(path, std::ios::binary);
        libraries.emplace_back(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
        if (libraries.back().empty())
            return std::printf("could not read %s\n", path), 2;
    }

    ComPtr<IDXGIAdapter1> adapter;
    std::wstring name;
    if (!pick_adapter(wanted, index, warp, adapter, name))
        return 3;
    auto umd = LARGE_INTEGER{};
    auto driver = std::string("unknown");
    if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd)))
        driver = std::to_string(HIWORD(umd.HighPart)) + "." + std::to_string(LOWORD(umd.HighPart)) + "."
               + std::to_string(HIWORD(umd.LowPart)) + "." + std::to_string(LOWORD(umd.LowPart));
    CHECK_HR(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_1, IID_PPV_ARGS(&device)));
    auto const queue_desc = D3D12_COMMAND_QUEUE_DESC{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
    CHECK_HR(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));
    CHECK_HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    auto const tlas = build_scene();

    // the global root signature, as SGL numbers the group's two members: u1 and t0 as root descriptors
    D3D12_ROOT_PARAMETER params[2] = {};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[0].Descriptor.ShaderRegister = 1;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    auto const root_desc = D3D12_ROOT_SIGNATURE_DESC{2, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> blob, error;
    CHECK_HR(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error));
    ComPtr<ID3D12RootSignature> root;
    CHECK_HR(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)));

    std::vector<D3D12_DXIL_LIBRARY_DESC> lib_descs(libraries.size());
    for (size_t l = 0; l < libraries.size(); ++l)
        lib_descs[l].DXILLibrary = {libraries[l].data(), libraries[l].size()};
    auto shader_config = D3D12_RAYTRACING_SHADER_CONFIG{.MaxPayloadSizeInBytes = 8, .MaxAttributeSizeInBytes = 8};
    auto pipeline_config = D3D12_RAYTRACING_PIPELINE_CONFIG{.MaxTraceRecursionDepth = 2};
    auto global_root = D3D12_GLOBAL_ROOT_SIGNATURE{root.Get()};
    auto hits = D3D12_HIT_GROUP_DESC{L"hits", D3D12_HIT_GROUP_TYPE_TRIANGLES, nullptr, L"ch", nullptr};
    std::vector<D3D12_STATE_SUBOBJECT> subobjects = {
        {D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG, &shader_config},
        {D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG, &pipeline_config},
        {D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &global_root},
        {D3D12_STATE_SUBOBJECT_TYPE_HIT_GROUP, &hits},
    };
    for (auto& d : lib_descs)
        subobjects.push_back({D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &d});
    auto const so_desc = D3D12_STATE_OBJECT_DESC{D3D12_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, UINT(subobjects.size()),
                                                 subobjects.data()};
    ComPtr<ID3D12StateObject> pipeline;
    CHECK_HR(device->CreateStateObject(&so_desc, IID_PPV_ARGS(&pipeline)));
    ComPtr<ID3D12StateObjectProperties> properties;
    CHECK_HR(pipeline.As(&properties));

    // three tables of two records each: the raygen; the misses of ray types 0 and 1; the hit group, for ray type 0 alone
    // A null record runs no shader: ray type 1 has no miss here, and only ever skips its closest hit.
    constexpr auto align = UINT64(D3D12_RAYTRACING_SHADER_TABLE_BYTE_ALIGNMENT);
    constexpr auto record = UINT64(D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES);
    unsigned char table[3 * align] = {};
    for (auto const [export_name, at] : {std::pair{L"rg", 0 * align}, std::pair{L"ms", 1 * align}, std::pair{L"hits", 2 * align}})
    {
        auto const* const id = properties->GetShaderIdentifier(export_name);
        if (!id)
            return std::printf("the libraries export no %ls\n", export_name), 2;
        std::memcpy(table + at, id, record);
    }
    auto const base = upload(table, sizeof(table))->GetGPUVirtualAddress();

    constexpr auto bytes = UINT64(sizeof(inputs));
    auto* const words = buffer(bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                               D3D12_RESOURCE_STATE_COPY_DEST);
    auto* const staged = upload(inputs, bytes);
    auto* const readback = buffer(bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    auto const list = new_list();
    list->CopyResource(words, staged);
    auto barrier = D3D12_RESOURCE_BARRIER{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION};
    barrier.Transition = {words, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COPY_DEST,
                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
    list->ResourceBarrier(1, &barrier);
    list->SetComputeRootSignature(root.Get());
    list->SetComputeRootUnorderedAccessView(0, words->GetGPUVirtualAddress());
    list->SetComputeRootShaderResourceView(1, tlas);
    list->SetPipelineState1(pipeline.Get());
    auto dispatch = D3D12_DISPATCH_RAYS_DESC{};
    dispatch.RayGenerationShaderRecord = {base, record};
    dispatch.MissShaderTable = {base + align, 2 * record, record};
    dispatch.HitGroupTable = {base + 2 * align, 2 * record, record};
    dispatch.Width = count;
    dispatch.Height = 1;
    dispatch.Depth = 1;
    list->DispatchRays(&dispatch);
    barrier.Transition = {words, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_COPY_SOURCE};
    list->ResourceBarrier(1, &barrier);
    list->CopyResource(readback, words);
    submit_and_wait(list.Get());

    int* seen = nullptr;
    auto const range = D3D12_RANGE{0, bytes};
    if (FAILED(readback->Map(0, &range, reinterpret_cast<void**>(&seen))) || !seen)
        return std::printf("device removed: 0x%08X\n", unsigned(device->GetDeviceRemovedReason())), 2;
    std::printf("values {%d, %d, %d, %d} | %ls | driver %s\n", seen[0], seen[1], seen[2], seen[3], name.c_str(),
                driver.c_str());
    auto const right = seen[0] == 50 && seen[1] == 50 && seen[2] == 50 && seen[3] == 50;
    readback->Unmap(0, nullptr);
    return right ? 0 : 1;
}
