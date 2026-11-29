// repro.exe <adapter-name-substring> <library.dxil>...
//
// For each DXIL library (exports "raygen" and "miss"), builds a ray tracing pipeline, dispatches 64 x 64 rays over
// a scene of one quad (two triangles, non-opaque) at z = 1, and checks what the ray generation shader wrote per
// ray: float4(candidate count, nearest candidate t, TraceRay's payload, 0). Every ray starts at z = 0 heading +z
// and crosses the quad once, so the expected values are (1, 1.0, 2 or 0, 0).
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

using Microsoft::WRL::ComPtr;

#define CHECK(x)                                                                                   \
    do                                                                                             \
    {                                                                                              \
        HRESULT hr_ = (x);                                                                         \
        if (FAILED(hr_))                                                                           \
        {                                                                                          \
            std::printf("%s failed: 0x%08lx (line %d)\n", #x, (unsigned long)hr_, __LINE__);       \
            std::exit(1);                                                                          \
        }                                                                                          \
    } while (0)

static ComPtr<ID3D12Device5> gDevice;
static ComPtr<ID3D12CommandQueue> gQueue;
static ComPtr<ID3D12CommandAllocator> gAlloc;
static ComPtr<ID3D12GraphicsCommandList4> gList;
static ComPtr<ID3D12Fence> gFence;
static UINT64 gFenceValue = 0;

static ComPtr<ID3D12Resource> Buffer(UINT64 size, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state,
                                     D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE)
{
    D3D12_HEAP_PROPERTIES hp = { heap };
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = size;
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    d.Flags = flags;
    ComPtr<ID3D12Resource> r;
    CHECK(gDevice->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&r)));
    return r;
}

static ComPtr<ID3D12Resource> Upload(const void* data, UINT64 size)
{
    auto r = Buffer(size, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    void* p;
    CHECK(r->Map(0, nullptr, &p));
    std::memcpy(p, data, size);
    r->Unmap(0, nullptr);
    return r;
}

static void Submit()
{
    CHECK(gList->Close());
    ID3D12CommandList* l = gList.Get();
    gQueue->ExecuteCommandLists(1, &l);
    CHECK(gQueue->Signal(gFence.Get(), ++gFenceValue));
    HANDLE e = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    CHECK(gFence->SetEventOnCompletion(gFenceValue, e));
    WaitForSingleObject(e, INFINITE);
    CloseHandle(e);
    CHECK(gAlloc->Reset());
    CHECK(gList->Reset(gAlloc.Get(), nullptr));
}

static void UavBarrier(ID3D12Resource* r)
{
    D3D12_RESOURCE_BARRIER b = {};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = r;
    gList->ResourceBarrier(1, &b);
}

static std::vector<char> ReadAll(const char* p)
{
    std::ifstream f(p, std::ios::binary);
    if (!f)
    {
        std::printf("cannot read %s\n", p);
        std::exit(1);
    }
    return { std::istreambuf_iterator<char>(f), {} };
}

static ComPtr<ID3D12Resource> BuildAccelerationStructure(const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS& in)
{
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO pb = {};
    gDevice->GetRaytracingAccelerationStructurePrebuildInfo(&in, &pb);
    auto as = Buffer(pb.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT,
                     D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    auto scratch = Buffer(pb.ScratchDataSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON,
                          D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC bd = {};
    bd.Inputs = in;
    bd.DestAccelerationStructureData = as->GetGPUVirtualAddress();
    bd.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
    gList->BuildRaytracingAccelerationStructure(&bd, 0, nullptr);
    UavBarrier(as.Get());
    Submit();
    return as;
}

int main(int argc, char** argv)
{
    if (argc < 3)
        return std::printf("usage: repro <adapter-name-substring> <library.dxil>...\n"), 2;
    // Set REPRO_DEBUG_LAYER=1 to run under the D3D12 debug layer (Graphics Tools optional feature); its messages
    // are printed at the end.
    const bool debugLayer = std::getenv("REPRO_DEBUG_LAYER") != nullptr;
    if (debugLayer)
    {
        ComPtr<ID3D12Debug> debug;
        CHECK(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)));
        debug->EnableDebugLayer();
    }
    ComPtr<IDXGIFactory6> factory;
    CHECK(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i)
    {
        DXGI_ADAPTER_DESC1 d;
        adapter->GetDesc1(&d);
        char name[128];
        WideCharToMultiByte(CP_UTF8, 0, d.Description, -1, name, sizeof(name), nullptr, nullptr);
        if (std::strstr(name, argv[1]))
        {
            LARGE_INTEGER umd = {};
            adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd);
            std::printf("adapter: %s, driver %u.%u.%u.%u\n", name, HIWORD(umd.HighPart), LOWORD(umd.HighPart),
                        HIWORD(umd.LowPart), LOWORD(umd.LowPart));
            break;
        }
        adapter.Reset();
    }
    if (!adapter)
        return std::printf("no adapter matches %s\n", argv[1]), 1;
    CHECK(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_1, IID_PPV_ARGS(&gDevice)));
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 o5 = {};
    CHECK(gDevice->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &o5, sizeof(o5)));
    if (o5.RaytracingTier < D3D12_RAYTRACING_TIER_1_1)
        return std::printf("ray tracing tier 1.1 not supported\n"), 1;
    D3D12_COMMAND_QUEUE_DESC qd = { D3D12_COMMAND_LIST_TYPE_DIRECT };
    CHECK(gDevice->CreateCommandQueue(&qd, IID_PPV_ARGS(&gQueue)));
    CHECK(gDevice->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&gAlloc)));
    CHECK(gDevice->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, gAlloc.Get(), nullptr, IID_PPV_ARGS(&gList)));
    CHECK(gDevice->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gFence)));

    // The scene: one quad at z = 1 covering x, y in [-0.1, 1.1], two triangles, no geometry flags (non-opaque, so
    // the inline query reports the hit as a candidate). One instance, identity transform.
    const float verts[] = {
        -0.1f, -0.1f, 1.0f, -0.1f, 1.1f, 1.0f, 1.1f, -0.1f, 1.0f,
        1.1f,  -0.1f, 1.0f, -0.1f, 1.1f, 1.0f, 1.1f, 1.1f,  1.0f,
    };
    auto vb = Upload(verts, sizeof(verts));
    D3D12_RAYTRACING_GEOMETRY_DESC geo = {};
    geo.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
    geo.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_NONE;
    geo.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
    geo.Triangles.VertexCount = 6;
    geo.Triangles.VertexBuffer.StartAddress = vb->GetGPUVirtualAddress();
    geo.Triangles.VertexBuffer.StrideInBytes = 12;
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS bi = {};
    bi.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    bi.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    bi.NumDescs = 1;
    bi.pGeometryDescs = &geo;
    auto blas = BuildAccelerationStructure(bi);

    D3D12_RAYTRACING_INSTANCE_DESC inst = {};
    inst.Transform[0][0] = inst.Transform[1][1] = inst.Transform[2][2] = 1.0f;
    inst.InstanceMask = 0xff;
    inst.AccelerationStructure = blas->GetGPUVirtualAddress();
    auto ib = Upload(&inst, sizeof(inst));
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS ti = {};
    ti.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    ti.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    ti.NumDescs = 1;
    ti.InstanceDescs = ib->GetGPUVirtualAddress();
    auto tlas = BuildAccelerationStructure(ti);

    // Global root signature: t0 the TLAS (root SRV), u0 the output (root UAV).
    D3D12_ROOT_PARAMETER rp[2] = {};
    rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    rp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    rp[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC rsd = { 2, rp };
    ComPtr<ID3DBlob> rsb, err;
    CHECK(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &rsb, &err));
    ComPtr<ID3D12RootSignature> rs;
    CHECK(gDevice->CreateRootSignature(0, rsb->GetBufferPointer(), rsb->GetBufferSize(), IID_PPV_ARGS(&rs)));

    const UINT kWidth = 64, kCount = kWidth * kWidth;
    int failures = 0;
    for (int arg = 2; arg < argc; ++arg)
    {
        std::vector<char> code = ReadAll(argv[arg]);
        auto out = Buffer(kCount * 16, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON,
                          D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        auto rb = Buffer(kCount * 16, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);

        D3D12_DXIL_LIBRARY_DESC lib = { { code.data(), code.size() }, 0, nullptr };
        D3D12_HIT_GROUP_DESC hg = { L"hitgroup", D3D12_HIT_GROUP_TYPE_TRIANGLES, nullptr, nullptr, nullptr };
        D3D12_RAYTRACING_SHADER_CONFIG sc = { 4, 8 };
        D3D12_RAYTRACING_PIPELINE_CONFIG pc = { 1 };
        D3D12_GLOBAL_ROOT_SIGNATURE grs = { rs.Get() };
        D3D12_STATE_SUBOBJECT sub[5] = {
            { D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &lib },
            { D3D12_STATE_SUBOBJECT_TYPE_HIT_GROUP, &hg },
            { D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG, &sc },
            { D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG, &pc },
            { D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &grs },
        };
        D3D12_STATE_OBJECT_DESC sod = { D3D12_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, 5, sub };
        ComPtr<ID3D12StateObject> so;
        CHECK(gDevice->CreateStateObject(&sod, IID_PPV_ARGS(&so)));
        ComPtr<ID3D12StateObjectProperties> props;
        CHECK(so.As(&props));
        // Shader table: one 64-byte record each for the ray generation shader, the miss shader and the hit group.
        std::vector<char> records(3 * D3D12_RAYTRACING_SHADER_TABLE_BYTE_ALIGNMENT, 0);
        std::memcpy(&records[0], props->GetShaderIdentifier(L"raygen"), D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES);
        std::memcpy(&records[64], props->GetShaderIdentifier(L"miss"), D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES);
        std::memcpy(&records[128], props->GetShaderIdentifier(L"hitgroup"), D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES);
        auto table = Upload(records.data(), records.size());

        gList->SetComputeRootSignature(rs.Get());
        gList->SetComputeRootShaderResourceView(0, tlas->GetGPUVirtualAddress());
        gList->SetComputeRootUnorderedAccessView(1, out->GetGPUVirtualAddress());
        gList->SetPipelineState1(so.Get());
        D3D12_DISPATCH_RAYS_DESC dr = {};
        const auto base = table->GetGPUVirtualAddress();
        dr.RayGenerationShaderRecord = { base, 64 };
        dr.MissShaderTable = { base + 64, 64, 64 };
        dr.HitGroupTable = { base + 128, 64, 64 };
        dr.Width = kWidth;
        dr.Height = kWidth;
        dr.Depth = 1;
        gList->DispatchRays(&dr);
        D3D12_RESOURCE_BARRIER b = {};
        b.Transition.pResource = out.Get();
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        gList->ResourceBarrier(1, &b);
        gList->CopyResource(rb.Get(), out.Get());
        Submit();
        float* p;
        CHECK(rb->Map(0, nullptr, (void**)&p));
        int wrong = 0;
        for (UINT i = 0; i < kCount; ++i)
        {
            const float* v = &p[i * 4];
            if (v[0] != 1.0f || std::fabs(v[1] - 1.0f) > 1e-5f)
                ++wrong;
        }
        std::printf("%s: ray (0, 0) wrote count %g, nearest t %.7g, traced %g; %d of %u rays wrong (expected count 1, "
                    "nearest t 1.0) -> %s\n",
                    argv[arg], p[0], p[1], p[2], wrong, kCount, wrong ? "FAIL" : "ok");
        rb->Unmap(0, nullptr);
        failures += wrong != 0;
    }
    if (debugLayer)
    {
        ComPtr<ID3D12InfoQueue> queue;
        CHECK(gDevice.As(&queue));
        const UINT64 count = queue->GetNumStoredMessages();
        std::printf("debug layer: %llu messages\n", (unsigned long long)count);
        for (UINT64 i = 0; i < count; ++i)
        {
            SIZE_T size = 0;
            queue->GetMessage(i, nullptr, &size);
            std::vector<char> m(size);
            auto* msg = reinterpret_cast<D3D12_MESSAGE*>(m.data());
            queue->GetMessage(i, msg, &size);
            std::printf("  %.*s\n", (int)msg->DescriptionByteLength, msg->pDescription);
        }
    }
    return failures;
}
