// NGX's NVSDK_NGX_D3D12_Init on a device of the Agility SDK's device factory, in a process whose global runtime did or did not start.
//
// Standalone: D3D12, DXGI and NVIDIA's NGX SDK alone.
// One process makes one device on the first NVIDIA adapter, then initializes NGX on it and prints the result:
//
//     repro.exe system                 D3D12CreateDevice, the runtime Windows carries
//     repro.exe global-factory         D3D12GetInterface(CLSID_D3D12DeviceFactory)->CreateDevice, the same runtime
//     repro.exe factory <agility bin>  ID3D12SDKConfiguration1::CreateDeviceFactory(<agility bin>)->CreateDevice
//     repro.exe check <agility bin>    D3D12CreateDevice asked with no device to return, then as `factory`
//     repro.exe warp <agility bin>     D3D12CreateDevice on WARP, released at once, then as `factory`
//     repro.exe load <agility bin>     LoadLibrary of the system's D3D12Core.dll, then as `factory`
//     repro.exe exported               D3D12CreateDevice in an executable exporting D3D12SDKVersion and D3D12SDKPath
//
// `exported`, and `factory .\D3D12\` on the same executable, need it built with /DREPRO_EXPORT_AGILITY and D3D12Core.dll in .\D3D12\.
// Prints the adapters, the device's LUID, then `ngx=0x<result> runtime=<path of the Agility D3D12Core loaded, or system>`.
// REPRO_NGX_VERBOSE set logs NGX verbosely.

// must precede d3d12.h: it defines the Agility headers' CLSID_D3D12SDKConfiguration, which the system d3d12.lib lacks
#include <initguid.h>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <psapi.h>
#include <wrl/client.h>

#include <nvsdk_ngx.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
// what NGX's static library itself reaches
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "user32.lib")

#ifdef REPRO_EXPORT_AGILITY
extern "C"
{
__declspec(dllexport) extern UINT const D3D12SDKVersion = D3D12_SDK_VERSION;
__declspec(dllexport) extern char const* D3D12SDKPath = ".\\D3D12\\";
}
#endif

using Microsoft::WRL::ComPtr;

namespace
{
// any 36-character id: NGX checks its shape, not its registration, for a custom engine
char const* const project_id = "a0f57b54-1daf-4934-90ae-c4035c19df04";

void print_ngx_log(char const* message, NVSDK_NGX_Logging_Level, NVSDK_NGX_Feature)
{
    std::printf("  ngx: %s", message);
}

/// Where the loaded Agility D3D12Core.dll lives, or "system" when none but Windows' own is loaded.
void runtime_path(char* out, DWORD size)
{
    std::snprintf(out, size, "system");
    HMODULE modules[512];
    DWORD needed = 0;
    if (!EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed))
        return;
    for (DWORD i = 0; i < needed / sizeof(HMODULE); ++i)
    {
        char path[MAX_PATH];
        if (GetModuleFileNameA(modules[i], path, MAX_PATH) == 0)
            continue;
        char const* name = std::strrchr(path, '\\');
        name = name != nullptr ? name + 1 : path;
        if (_stricmp(name, "D3D12Core.dll") == 0 && _strnicmp(path, "C:\\WINDOWS\\", 11) != 0)
            std::snprintf(out, size, "%s", path);
    }
}

[[nodiscard]] bool is(char const* arm, char const* name)
{
    return std::strcmp(arm, name) == 0;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::printf("usage: repro.exe system | global-factory | exported | factory|check|warp|load <agility bin>\n");
        return 2;
    }
    char const* const arm = argv[1];
    char const* const agility = argc >= 3 ? argv[2] : nullptr;

    ComPtr<IDXGIFactory6> dxgi;
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&dxgi))))
        return 2;
    ComPtr<IDXGIAdapter1> adapter;
    {
        ComPtr<IDXGIAdapter1> each;
        for (UINT i = 0; dxgi->EnumAdapters1(i, &each) != DXGI_ERROR_NOT_FOUND; ++i)
        {
            DXGI_ADAPTER_DESC1 desc;
            each->GetDesc1(&desc);
            std::printf("adapter %u: vendor %04x luid %08lx:%08lx %ls\n", i, desc.VendorId, desc.AdapterLuid.HighPart,
                        desc.AdapterLuid.LowPart, desc.Description);
            if (desc.VendorId == 0x10DE && adapter == nullptr)
                adapter = each;
        }
    }
    if (adapter == nullptr)
    {
        std::printf("no NVIDIA adapter\n");
        return 2;
    }

    // what the process does with the global runtime before its Agility factory makes the device
    if (is(arm, "check"))
        std::printf("check: 0x%08lx\n",
                    D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_1, __uuidof(ID3D12Device), nullptr));
    else if (is(arm, "warp"))
    {
        ComPtr<IDXGIAdapter> warp;
        ComPtr<ID3D12Device> released;
        if (FAILED(dxgi->EnumWarpAdapter(IID_PPV_ARGS(&warp)))
            || FAILED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&released))))
        {
            std::printf("no WARP device\n");
            return 2;
        }
    }
    else if (is(arm, "load"))
        std::printf("load: %p\n", static_cast<void*>(LoadLibraryA("C:\\Windows\\System32\\D3D12Core.dll")));

    ComPtr<ID3D12Device> device;
    if (is(arm, "system") || is(arm, "exported"))
    {
        if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_1, IID_PPV_ARGS(&device))))
        {
            std::printf("D3D12CreateDevice failed\n");
            return 2;
        }
    }
    else if (is(arm, "global-factory"))
    {
        ComPtr<ID3D12DeviceFactory> factory;
        if (FAILED(D3D12GetInterface(CLSID_D3D12DeviceFactory, IID_PPV_ARGS(&factory)))
            || FAILED(factory->CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_1, IID_PPV_ARGS(&device))))
        {
            std::printf("the global device factory made no device\n");
            return 2;
        }
    }
    else if ((is(arm, "factory") || is(arm, "check") || is(arm, "warp") || is(arm, "load")) && agility != nullptr)
    {
        ComPtr<ID3D12SDKConfiguration1> configuration;
        ComPtr<ID3D12DeviceFactory> factory;
        if (FAILED(D3D12GetInterface(CLSID_D3D12SDKConfiguration, IID_PPV_ARGS(&configuration)))
            || FAILED(configuration->CreateDeviceFactory(D3D12_SDK_VERSION, agility, IID_PPV_ARGS(&factory)))
            || FAILED(factory->CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_1, IID_PPV_ARGS(&device))))
        {
            std::printf("the Agility device factory made no device\n");
            return 2;
        }
    }
    else
    {
        std::printf("unknown arm %s\n", arm);
        return 2;
    }

    auto const device_luid = device->GetAdapterLuid();
    std::printf("device luid %08lx:%08lx\n", device_luid.HighPart, device_luid.LowPart);

    auto info = NVSDK_NGX_FeatureCommonInfo{};
    info.LoggingInfo.LoggingCallback = print_ngx_log;
    info.LoggingInfo.MinimumLoggingLevel
        = std::getenv("REPRO_NGX_VERBOSE") != nullptr ? NVSDK_NGX_LOGGING_LEVEL_VERBOSE : NVSDK_NGX_LOGGING_LEVEL_ON;
    info.LoggingInfo.DisableOtherLoggingSinks = true;
    auto const result = NVSDK_NGX_D3D12_Init_with_ProjectID(project_id, NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0", L".",
                                                            device.Get(), &info);
    char runtime[MAX_PATH];
    runtime_path(runtime, MAX_PATH);
    std::printf("ngx=0x%08x runtime=%s\n", unsigned(result), runtime);
    if (NVSDK_NGX_SUCCEED(result))
        NVSDK_NGX_D3D12_Shutdown1(device.Get());
    return 0;
}
