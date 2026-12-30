// Creates one ray-tracing pipeline from a DXIL library (or, with --compute, one compute pipeline from a compute
// shader) on the first adapter of a PCI vendor, with or without the D3D12 debug layer, and prints every message the
// debug layer reports while it does.
// usage: repro.exe <container> [--compute] [--debug-layer] [--vendor <hex id, default 10de (NVIDIA)>]
// It exits 0 when the pipeline was created, 3 when creation failed with an HRESULT, and 2 without an adapter or device.
// A crash inside the driver, or the driver ending the process, ends it with another code, which run.py reads.
// Built with /DAGILITY_SDK_VERSION=<n> it runs on the Agility SDK runtime in the D3D12 folder beside it.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")

#ifdef AGILITY_SDK_VERSION
extern "C" __declspec(dllexport) UINT const D3D12SDKVersion = AGILITY_SDK_VERSION;
extern "C" __declspec(dllexport) char const* const D3D12SDKPath = ".\\D3D12\\";
#endif

using Microsoft::WRL::ComPtr;

static void CALLBACK print_message(D3D12_MESSAGE_CATEGORY, D3D12_MESSAGE_SEVERITY severity, D3D12_MESSAGE_ID id,
                                   LPCSTR text, void*)
{
    std::printf("debug layer (severity %d, id %d): %s\n", int(severity), int(id), text);
    std::fflush(stdout);
}

int main(int argc, char** argv)
{
    if (argc < 2)
        return std::printf("usage: repro.exe <container> [--compute] [--debug-layer] [--vendor <hex>]\n"), 2;
    auto vendor = 0x10DEu;
    auto debug_layer = false;
    auto compute = false;
    for (int i = 2; i < argc; ++i)
        if (!std::strcmp(argv[i], "--debug-layer"))
            debug_layer = true;
        else if (!std::strcmp(argv[i], "--compute"))
            compute = true;
        else if (!std::strcmp(argv[i], "--vendor") && i + 1 < argc)
            vendor = unsigned(std::strtoul(argv[++i], nullptr, 16));

    std::ifstream file(argv[1], std::ios::binary);
    auto const code = std::vector<char>(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());

    // the debug layer alone; GPU-based validation is not needed
    if (debug_layer)
    {
        ComPtr<ID3D12Debug> debug;
        if (FAILED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))
            return std::printf("no debug layer (Graphics Tools not installed?)\n"), 2;
        debug->EnableDebugLayer();
    }

    ComPtr<IDXGIFactory4> factory;
    CreateDXGIFactory2(0, IID_PPV_ARGS(&factory));
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf()) != DXGI_ERROR_NOT_FOUND; ++i)
    {
        DXGI_ADAPTER_DESC1 desc = {};
        adapter->GetDesc1(&desc);
        if (desc.VendorId == vendor)
        {
            std::printf("adapter: %ls\n", desc.Description);
            break;
        }
    }
    if (!adapter)
        return std::printf("no adapter of vendor %04x\n", vendor), 2;

    ComPtr<ID3D12Device5> device;
    if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device))))
        return std::printf("no device\n"), 2;
    ComPtr<ID3D12InfoQueue1> queue;
    DWORD cookie = 0;
    if (debug_layer && SUCCEEDED(device.As(&queue)))
        queue->RegisterMessageCallback(print_message, D3D12_MESSAGE_CALLBACK_FLAG_NONE, nullptr, &cookie);

    // u0 as a root descriptor, which is all the shader binds
    D3D12_ROOT_PARAMETER param = {};
    param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    param.Descriptor = {0, 0};
    D3D12_ROOT_SIGNATURE_DESC const root_desc = {1, &param, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> blob, error;
    if (FAILED(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error)))
        return std::printf("no root signature\n"), 2;
    ComPtr<ID3D12RootSignature> root;
    device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root));

    std::printf("creating the %s pipeline from %zu bytes%s\n", compute ? "compute" : "ray-tracing", code.size(),
                debug_layer ? ", debug layer on" : "");
    std::fflush(stdout);
    if (compute)
    {
        D3D12_COMPUTE_PIPELINE_STATE_DESC desc = {};
        desc.pRootSignature = root.Get();
        desc.CS = {code.data(), code.size()};
        ComPtr<ID3D12PipelineState> pso;
        HRESULT const hr = device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pso));
        std::printf("CreateComputePipelineState: hr=0x%08X\n", unsigned(hr));
        return SUCCEEDED(hr) ? 0 : 3;
    }

    // the library whole, its root signature, and the smallest shader and pipeline configuration
    D3D12_DXIL_LIBRARY_DESC library = {{code.data(), code.size()}, 0, nullptr};
    D3D12_GLOBAL_ROOT_SIGNATURE global = {root.Get()};
    D3D12_RAYTRACING_SHADER_CONFIG shader_config = {16, 8};
    D3D12_RAYTRACING_PIPELINE_CONFIG pipeline_config = {1};
    D3D12_STATE_SUBOBJECT const subobjects[] = {
        {D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, &library},
        {D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, &global},
        {D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG, &shader_config},
        {D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG, &pipeline_config},
    };
    D3D12_STATE_OBJECT_DESC const desc = {D3D12_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE, UINT(std::size(subobjects)),
                                          subobjects};
    ComPtr<ID3D12StateObject> state;
    HRESULT const hr = device->CreateStateObject(&desc, IID_PPV_ARGS(&state));
    std::printf("CreateStateObject: hr=0x%08X\n", unsigned(hr));
    return SUCCEEDED(hr) ? 0 : 3;
}
