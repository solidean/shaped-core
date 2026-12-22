// dx12 context bring-up: debug layer, adapter selection, device + queue creation.

#include <clean-core/common/log.hh>
#include <clean-core/common/profiling.hh>
#include <clean-core/error/optional.hh>
#include <clean-core/platform/environment.hh>
#include <clean-core/string/conversion.hh> // utf16_to_utf8 — DXGI_ADAPTER_DESC1::Description is wide
#include <clean-core/string/format.hh>
#include <clean-core/string/print.hh>
#include <clean-core/thread/atomic.hh>
#include <clean-core/thread/mutex.hh>
#include <shaped-graphics/backends/dx12/dx12_context.hh>
#include <shaped-graphics/backends/dx12/dx12_debug_layer.hh>
#include <shaped-graphics/backends/dx12/dx12_dred.hh>
#include <shaped-graphics/backends/dx12/dx12_runtime.hh>
#include <shaped-graphics/context/gpu_selector.hh>
#include <shaped-graphics/context/native_debug_info.hh>

// ID3D12Debug / ID3D12InfoQueue1, the debug-layer interfaces, live in the SDK-layers header, separate from d3d12.h.
#include <d3d12sdklayers.h>

namespace sg::backend::dx12
{
namespace
{
/// Whether an HRESULT says the GPU went away rather than that it cannot do what was asked.
///
/// The distinction decides whether looking at the NEXT adapter is sensible: an adapter that does not support
/// feature level 11_0 is simply not a candidate, and one that just reset is a machine in trouble.
[[nodiscard]] bool is_device_loss_hresult(HRESULT hr)
{
    return hr == DXGI_ERROR_DEVICE_RESET || hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_HUNG;
}

/// What searching for a hardware adapter found.
enum class adapter_search
{
    found,       ///< `out` holds it
    none,        ///< no hardware adapter supports D3D12 here
    device_lost, ///< one reported a reset/removal, and that is NOT a reason to go and use a different GPU
};

struct adapter_search_result
{
    adapter_search status = adapter_search::none;
    HRESULT device_loss_hr = S_OK;
    /// Why the first adapter the search skipped for being below sg's floor was skipped; empty where none was.
    cc::string refusal;
};

constexpr UINT k_microsoft_vendor_id = 0x1414;

/// Whether an adapter is WARP rather than a GPU — which DXGI's software flag alone does not say.
/// Microsoft ships no GPU, and a GPU-less Windows on ARM host enumerates the Basic Render Driver (0x1414:0x008c)
/// twice, once WITHOUT the flag: taken for hardware, it runs every "hardware" test on a WARP that fastfails there.
/// docs/bugs-external/warp-arm64-pac-fastfail/readme.md has the evidence.
[[nodiscard]] bool is_software_adapter(DXGI_ADAPTER_DESC1 const& desc)
{
    return (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0 || desc.VendorId == k_microsoft_vendor_id;
}

/// Adapter `i` in high-performance order where DXGI offers one, else in its plain enumeration order.
///
/// Plain order puts the adapter driving the display first, which on a hybrid laptop is the integrated GPU.
[[nodiscard]] HRESULT enum_adapter(IDXGIFactory4* factory, UINT i, ComPtr<IDXGIAdapter1>& out)
{
    if (ComPtr<IDXGIFactory6> factory6; SUCCEEDED(factory->QueryInterface(IID_PPV_ARGS(&factory6))))
        return factory6->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                    IID_PPV_ARGS(out.ReleaseAndGetAddressOf()));
    return factory->EnumAdapters1(i, out.ReleaseAndGetAddressOf());
}

/// The name DXGI gives an adapter; Description is a fixed-size WCHAR buffer, NUL-terminated within it.
[[nodiscard]] cc::string adapter_name(DXGI_ADAPTER_DESC1 const& desc)
{
    auto const capacity = isize(sizeof(desc.Description) / sizeof(desc.Description[0]));
    auto length = isize(0);
    while (length < capacity && desc.Description[length] != L'\0')
        ++length;
    return cc::utf16_to_utf8(cc::span<char16_t const>(reinterpret_cast<char16_t const*>(desc.Description), length));
}

/// Every hardware adapter's name, for an error that says what a selector could have matched.
[[nodiscard]] cc::string hardware_adapter_names(IDXGIFactory4* factory)
{
    auto names = cc::string();
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf()) != DXGI_ERROR_NOT_FOUND; ++i)
    {
        DXGI_ADAPTER_DESC1 desc = {};
        if (FAILED(adapter->GetDesc1(&desc)) || is_software_adapter(desc))
            continue;
        names += names.empty() ? "" : ", ";
        names += adapter_name(desc);
    }
    return names.empty() ? cc::string("none") : names;
}

cc::optional<cc::string> check_shader_model(ID3D12Device* device, IDXGIAdapter1* adapter);

/// The first hardware adapter that supports D3D12 and that `selector` asks for (sg::gpu_selector_matches), into `out`.
/// The discrete GPU comes before an integrated one.
/// WARP is skipped here, so falling back to it is always the caller's explicit choice.
///
/// With `check_floor`, an adapter below sg's shader model is skipped too, and the next one that matches is taken.
/// That creates a device on each candidate, so it is for context creation alone, after the debug layer is settled.
/// Without it nothing creates a device, which is what a probe before the first context needs.
///
/// **A device-loss HRESULT stops the search rather than skipping the adapter.**
/// Treating a reset GPU as "unsuitable" and quietly moving to the next one migrates the whole process to a
/// different physical device, which nobody asked for and which surfaces much later as something unrelated.
/// A reset is what `is_device_lost()` exists to report, so it is reported.
adapter_search_result find_hardware_adapter(IDXGIFactory4* factory,
                                            ComPtr<IDXGIAdapter1>& out,
                                            cc::string_view selector,
                                            bool check_floor)
{
    auto refusal = cc::string();
    for (UINT i = 0; enum_adapter(factory, i, out) != DXGI_ERROR_NOT_FOUND; ++i)
    {
        DXGI_ADAPTER_DESC1 ad = {};
        out->GetDesc1(&ad);
        if (is_software_adapter(ad) || !sg::gpu_selector_matches(selector, u32(ad.VendorId), adapter_name(ad)))
            continue;

        // A null out-param probes D3D12 support (FL 11_0) without creating a device.
        HRESULT const hr = create_d3d12_device(out.Get(), D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), nullptr);
        if (SUCCEEDED(hr) && !check_floor)
            return {.status = adapter_search::found};
        if (SUCCEEDED(hr))
        {
            ComPtr<ID3D12Device> device;
            auto const created = create_d3d12_device(out.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device));
            if (FAILED(created) && is_device_loss_hresult(created))
            {
                out = nullptr;
                return {.status = adapter_search::device_lost, .device_loss_hr = created};
            }
            auto const below
                = SUCCEEDED(created) ? check_shader_model(device.Get(), out.Get()) : cc::optional<cc::string>();
            if (SUCCEEDED(created) && !below.has_value())
                return {.status = adapter_search::found};
            if (below.has_value() && refusal.empty())
                refusal = below.value();
            continue;
        }

        if (is_device_loss_hresult(hr))
        {
            out = nullptr;
            return {.status = adapter_search::device_lost, .device_loss_hr = hr};
        }
    }
    out = nullptr;
    return {.status = adapter_search::none, .refusal = cc::move(refusal)};
}

/// What `SC_DX12_ADAPTER` asks of this process.
enum class adapter_pin : u8
{
    none,
    hardware,
    warp,
    /// Both hidden: a host with no dx12 adapter at all, which is what a GPU-less CI job without WARP is.
    nothing,
};

/// Read on every call rather than once, so a test that sets the variable sees it take effect.
/// An unrecognized value is ignored, and said so once per process.
adapter_pin read_adapter_pin()
{
    auto const value = cc::environment_variable("SC_DX12_ADAPTER");
    if (!value.has_value())
        return adapter_pin::none;
    if (value.value() == "warp")
        return adapter_pin::warp;
    if (value.value() == "hardware")
        return adapter_pin::hardware;
    if (value.value() == "none")
        return adapter_pin::nothing;

    static auto warned = cc::atomic_flag();
    if (!warned.test_and_set())
        CC_LOG_WARNING("SC_DX12_ADAPTER='{}' is ignored: the accepted values are 'hardware', 'warp' and 'none'",
                       value.value());
    return adapter_pin::none;
}

/// The identity of the WARP this process loaded: its file version and its last-write time, or empty when none is loaded yet.
///
/// A d3d10warp.dll beside the executable replaces the system one, which DXGI does not see: it reports the same adapter
/// either way, so this is what tells the two apart.
/// The write time is in it because WARP 1.0.21 rejects a pipeline blob written through a copy of itself with another
/// write time, byte-identical or not, and the creation time does not matter; measured with copies staged beside two binaries.
cc::string loaded_warp_identity()
{
    auto const module = GetModuleHandleW(L"d3d10warp.dll");
    if (module == nullptr)
        return {};

    wchar_t path[MAX_PATH] = {};
    if (GetModuleFileNameW(module, path, MAX_PATH) == 0)
        return {};

    DWORD ignored = 0;
    auto const size = GetFileVersionInfoSizeW(path, &ignored);
    if (size == 0)
        return {};
    auto data = cc::vector<byte>::create_defaulted(isize(size));
    if (!GetFileVersionInfoW(path, 0, size, data.data()))
        return {};

    VS_FIXEDFILEINFO* fixed = nullptr;
    UINT fixed_size = 0;
    if (!VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&fixed), &fixed_size) || fixed == nullptr)
        return {};

    WIN32_FILE_ATTRIBUTE_DATA attributes = {};
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &attributes))
        return {};
    auto const written
        = (u64(attributes.ftLastWriteTime.dwHighDateTime) << 32) | attributes.ftLastWriteTime.dwLowDateTime;

    return cc::format("{}.{}.{}.{} written {}", u16(fixed->dwFileVersionMS >> 16), u16(fixed->dwFileVersionMS & 0xFFFF),
                      u16(fixed->dwFileVersionLS >> 16), u16(fixed->dwFileVersionLS & 0xFFFF), written);
}

void log_adapter(sg::adapter_info const& info)
{
    CC_LOG_INFO("dx12 context on '{}', driver {}", info.name, info.driver_version);
}

void log_warp_fallback(cc::string_view refusal)
{
    CC_LOG_WARNING("dx12 takes WARP: {}", refusal);
}

void log_no_clusters_and_ptlas(HRESULT hr)
{
    CC_LOG_INFO("the preview runtime runs, but the driver reports no clustered geometry or partitioned TLAS "
                "(OPTIONS_RAYTRACING2 hr=0x{:08X})",
                u32(hr));
}

/// What DXGI says about the adapter that was picked.
///
/// The driver version comes from CheckInterfaceSupport, which is the only place d3d12 exposes one at all.
/// It fails on WARP and on some drivers, and the empty string it then leaves correctly reads as "unknown" rather than
/// as a version anyone should compare.
/// On WARP, once a device exists, the loaded module's identity replaces it: pipeline blobs are keyed on it, and
/// one WARP rejects the blobs another wrote, which the debug layer reports on every pipeline.
/// The Agility SDK's runtime is named after it for the same reason.
sg::adapter_info describe_adapter(IDXGIAdapter1* adapter)
{
    auto info = sg::adapter_info();

    DXGI_ADAPTER_DESC1 desc = {};
    if (FAILED(adapter->GetDesc1(&desc)))
        return info;

    info.name = adapter_name(desc);

    info.vendor_id = u32(desc.VendorId);
    info.device_id = u32(desc.DeviceId);
    info.is_software = is_software_adapter(desc);
    info.luid = u64(desc.AdapterLuid.LowPart) | (u64(u32(desc.AdapterLuid.HighPart)) << 32);

    // What the board has, which is NOT the budget this process gets — see adapter_info.
    // Zero is a real answer for an integrated GPU, so it is reported rather than treated as absent.
    info.dedicated_video_memory_bytes = i64(desc.DedicatedVideoMemory);

    LARGE_INTEGER umd = {};
    if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd)))
        info.driver_version = cc::format("{}.{}.{}.{}", u16(umd.HighPart >> 16), u16(umd.HighPart & 0xFFFF),
                                         u16(umd.LowPart >> 16), u16(umd.LowPart & 0xFFFF));
    // NVIDIA's release is the user-mode version's last five digits: 32.0.16.2147 is 621.47.
    if (umd.QuadPart != 0 && info.vendor_id == 0x10de && !info.is_software)
    {
        auto const digits = u32(u16(umd.LowPart >> 16) % 10) * 10000 + u32(u16(umd.LowPart & 0xFFFF));
        info.release = sg::driver_release{.major = digits / 100, .minor = digits % 100};
    }
    if (info.is_software)
        if (auto warp = loaded_warp_identity(); !warp.empty())
            info.driver_version = cc::move(warp);
    // The runtime is part of what a pipeline blob depends on: the Agility SDK's rejects the system runtime's, and back.
    if (runs_agility_runtime())
    {
#if SG_HAS_AGILITY_PREVIEW
        info.driver_version += cc::format(" (Agility SDK {} preview)", D3D12_PREVIEW_SDK_VERSION);
#else
        info.driver_version += cc::format(" (Agility SDK {})", D3D12_SDK_VERSION);
#endif
    }

    return info;
}

/// The shader model every shader sg runs is compiled for, which is DXC's default profile and what SGL's HLSL relies on.
constexpr auto k_required_shader_model = D3D_SHADER_MODEL_6_8;

/// An error naming the adapter and its driver when the device cannot run shaders of `k_required_shader_model`.
///
/// Checked at creation because the driver otherwise refuses each pipeline with a bare E_INVALIDARG.
/// A runtime that does not know the model fails the query itself, which is the same answer.
cc::optional<cc::string> check_shader_model(ID3D12Device* device, IDXGIAdapter1* adapter)
{
    auto data = D3D12_FEATURE_DATA_SHADER_MODEL{.HighestShaderModel = k_required_shader_model};
    auto const queried = SUCCEEDED(check_feature_support(device, D3D12_FEATURE_SHADER_MODEL, &data, sizeof(data)));
    if (queried && data.HighestShaderModel >= k_required_shader_model)
        return {};

    auto const info = describe_adapter(adapter);
    auto const driver = info.driver_version.empty() ? cc::string("unknown") : info.driver_version;
    auto const reached = queried ? cc::format("supports shader model {}.{} at most", int(data.HighestShaderModel) >> 4,
                                              int(data.HighestShaderModel) & 0xF)
                                 : cc::string("does not report shader model support");
    return cc::format("the dx12 adapter '{}' (driver {}) {}, and sg compiles every shader for shader model {}.{}; "
                      "updating the GPU driver usually raises it",
                      info.name, driver, reached, int(k_required_shader_model) >> 4, int(k_required_shader_model) & 0xF);
}

dx12_message_severity to_sg_severity(D3D12_MESSAGE_SEVERITY severity)
{
    switch (severity)
    {
    case D3D12_MESSAGE_SEVERITY_CORRUPTION:
        return dx12_message_severity::corruption;
    case D3D12_MESSAGE_SEVERITY_ERROR:
        return dx12_message_severity::error;
    case D3D12_MESSAGE_SEVERITY_WARNING:
        return dx12_message_severity::warning;
    case D3D12_MESSAGE_SEVERITY_INFO:
        return dx12_message_severity::info;
    default:
        return dx12_message_severity::message;
    }
}

/// Relays one debug-layer message at the level the debug layer itself assigned it.
///
/// Mapping rather than flattening: a corruption message and an info message are not the same news, and a reader
/// filtering to warnings and above is exactly who needs the difference.
void log_debug_layer_message(dx12_message_severity severity, char const* description)
{
    switch (severity)
    {
    case dx12_message_severity::corruption:
    case dx12_message_severity::error:
        CC_LOG_ERROR("debug layer: {}", description);
        break;
    case dx12_message_severity::warning:
        CC_LOG_WARNING("debug layer: {}", description);
        break;
    default:
        CC_LOG_INFO("debug layer: {}", description);
        break;
    }
}

// Every context whose callback is registered, oldest first.
//
// D3D12 hands one debug-layer message to every callback registered on the DEVICE that raised it, and hands two contexts
// on one adapter the same device — so a message logged by each context without a listener would print once per context.
// Only per device, though: a WARP context and a hardware context never see each other's messages.
// So the oldest context without a listener ON THE SAME DEVICE is the one that logs, which makes it once per device.
cc::mutex<cc::vector<dx12_context const*>> g_registered_contexts;

// Whether a message is the debug layer's false error about the refit this thread records of a compacted BLAS.
// The id alone does not say: every invalid acceleration-structure build shares it.
[[nodiscard]] bool is_compacted_refit_false_error(D3D12_MESSAGE_ID id, cc::string_view description)
{
    return compacted_refit_scope::is_open() && id == D3D12_MESSAGE_ID_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INVALID
        && description.contains("pDesc->DestAccelerationStructureData + SizeInBytes")
        && description.contains("exceeds end of the virtual address range");
}

// Validation messages, handed to the context's listener or logged at the debug layer's own severity when it has none.
// Registered on the device's info queue when the debug layer is active, and runs on whatever thread the runtime raises the message from.
void CALLBACK dx12_message_callback(D3D12_MESSAGE_CATEGORY /*category*/,
                                    D3D12_MESSAGE_SEVERITY severity,
                                    D3D12_MESSAGE_ID id,
                                    LPCSTR description,
                                    void* context)
{
    if (is_compacted_refit_false_error(id, description))
        return;

    auto const level = to_sg_severity(severity);
    auto* const ctx = static_cast<dx12_context*>(context);
    if (ctx != nullptr && ctx->_message_callback.is_valid())
    {
        ctx->_message_callback(level, description);
        return;
    }

    if (ctx == nullptr)
    {
        log_debug_layer_message(level, description);
        return;
    }

    auto const is_logger = g_registered_contexts.lock(
        [&](cc::vector<dx12_context const*>& contexts)
        {
            for (auto const* const c : contexts)
                if (c->_device.Get() == ctx->_device.Get() && !c->_message_callback.is_valid())
                    return c == ctx;
            return false;
        });
    if (is_logger)
        log_debug_layer_message(level, description);
}

// Whether the one-shot below has RUN, whatever it found.
// Deliberately not the same question as whether the layer is on: a host without the Graphics Tools feature has nothing
// to activate, and must not look like a process that could still activate one -- otherwise the best-effort miss turns
// into a hard refusal for every later context.
cc::atomic<bool>& debug_layer_activation_attempted()
{
    static cc::atomic<bool> attempted = false;
    return attempted;
}

// Whether the layer is actually validating this process, which is the question the message callback asks.
cc::atomic<bool>& debug_layer_active()
{
    static cc::atomic<bool> active = false;
    return active;
}

// Whether this process has brought up a D3D12 device yet.
// Set once a device is created, WARP included -- the debug layer is process-wide, so a software device closes the window just as a hardware one does.
cc::atomic<bool>& process_has_device()
{
    static cc::atomic<bool> has_device = false;
    return has_device;
}
// Activates the D3D12 debug layer for the whole process, at most once, and reports whether it is available.
//
// EnableDebugLayer is a PROCESS-wide switch rather than a per-device one, so calling it per context creation is both redundant and unsafe:
// with several contexts coming up at once, one thread flipping it while another is inside CreateDXGIFactory2 makes that call fail with DXGI_ERROR_INVALID_CALL.
// A function-local static gives thread-safe once-only initialization and hands every later caller the same answer.
//
// It must also precede this process's FIRST DEVICE, which is the constraint with teeth.
// Arming the layer once a device exists does not merely fail to validate it: on an NVIDIA driver it RESETS the adapter,
// and every D3D12CreateDevice probe on that adapter then returns DXGI_ERROR_DEVICE_RESET while the GPU itself is fine.
// A process that wants validation therefore has to ask for it on the first context it creates, which is what debug_layer_activation_attempted guards below.
//
// One-way by construction, and deliberately so: a context created earlier may still be relying on the layer, so nothing here ever turns it back off.
//
// Best-effort: the layer needs the "Graphics Tools" feature, and a host without it runs unvalidated rather than failing to create a context.
bool activate_global_debug_layer_once()
{
    static bool const active = []
    {
        // Marked before anything can fail, and before any device exists: this records that the process has had its
        // one chance to activate, which is what the late-activation guard tests.
        debug_layer_activation_attempted() = true;

        ComPtr<ID3D12Debug> debug;
        if (FAILED(get_d3d12_configuration(CLSID_D3D12Debug, IID_PPV_ARGS(&debug))))
            return false;
        debug->EnableDebugLayer();
        debug_layer_active() = true;
        return true;
    }();
    return active;
}

// Routes D3D12 validation messages to dx12_message_callback, with `ctx` as the listener to consult.
// Registered once the context object exists, so anything the runtime raises during creation still takes the stderr path.
// Best-effort: needs ID3D12InfoQueue1, and is silently skipped when the interface isn't available.
u32 register_debug_callback(ID3D12Device* device, dx12_context* ctx)
{
    ComPtr<ID3D12InfoQueue1> info_queue;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&info_queue))))
        return 0;

    // Listed before the registration, so no message can reach this context's callback while it is missing from the list.
    g_registered_contexts.lock([&](cc::vector<dx12_context const*>& contexts) { contexts.push_back(ctx); });

    DWORD cookie = 0;
    if (FAILED(info_queue->RegisterMessageCallback(&dx12_message_callback, D3D12_MESSAGE_CALLBACK_FLAG_NONE, ctx,
                                                   &cookie)))
    {
        g_registered_contexts.lock([&](cc::vector<dx12_context const*>& contexts) { contexts.remove_first_value(ctx); });
        return 0;
    }
    return u32(cookie);
}
} // namespace

void dx12_context::unregister_message_callback()
{
    if (_message_callback_cookie == 0 || !_device)
        return;

    ComPtr<ID3D12InfoQueue1> info_queue;
    if (SUCCEEDED(_device->QueryInterface(IID_PPV_ARGS(&info_queue))))
        info_queue->UnregisterMessageCallback(DWORD(_message_callback_cookie));
    _message_callback_cookie = 0;

    // After the runtime stopped calling it, and never under the lock across the unregister, which may wait on a callback in flight.
    g_registered_contexts.lock([&](cc::vector<dx12_context const*>& contexts) { contexts.remove_first_value(this); });
}
} // namespace sg::backend::dx12

bool sg::backend::dx12::has_hardware_adapter()
{
    if (auto const pin = read_adapter_pin(); pin == adapter_pin::warp || pin == adapter_pin::nothing)
        return false;

    static bool const has = []
    {
        ComPtr<IDXGIFactory4> factory;
        if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))))
            return false;
        ComPtr<IDXGIAdapter1> adapter;
        // A reset adapter is still a hardware adapter: answering `false` here would quietly hand the run to
        // WARP, which is the same substitution this function's caller is trying to avoid.
        return find_hardware_adapter(factory.Get(), adapter, {}, false).status != adapter_search::none;
    }();
    return has;
}

namespace sg
{
cc::vector<adapter_info> enumerate_dx12_adapters()
{
    auto out = cc::vector<adapter_info>();
    backend::dx12::ComPtr<IDXGIFactory4> factory;
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))))
        return out;
    backend::dx12::ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf()) != DXGI_ERROR_NOT_FOUND; ++i)
    {
        // A null out-param probes D3D12 support without creating a device.
        if (SUCCEEDED(backend::dx12::create_d3d12_device(adapter.Get(), D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device),
                                                         nullptr)))
            out.push_back(backend::dx12::describe_adapter(adapter.Get()));
    }
    return out;
}

cc::result<context_handle> create_dx12_context(backend::dx12::dx12_config const& config)
{
    // Adapter selection, device creation and every resource system's setup — tens of milliseconds, and the first
    // thing anyone looks at when a program is slow to show a window.
    CC_RECORD_SCOPE("sg.context.create");

    // Held across the whole creation, including a failed one destroying its half-built context; see impl/device_lifecycle.hh.
    sg::impl::device_lifecycle_hold const lifecycle;

    using namespace sg::backend::dx12;

    // No DXGI_CREATE_FACTORY_DEBUG here, deliberately.
    // That flag turns on DXGI's OWN message queue, which nothing in sg reads — validation reaches us through the device's ID3D12InfoQueue1 instead (see register_debug_callback).
    // It also makes concurrent context creation fail: CreateDXGIFactory2 with it set intermittently returns DXGI_ERROR_INVALID_CALL when several threads are in there at once.
    // So it was pure cost.
    UINT const factory_flags = 0;
    // Refused rather than done anyway: activating the layer now would reset the adapter, and that would surface
    // later as a GPU looking broken to every context this process creates afterwards.
    if (config.activate_global_debug_layer && !debug_layer_activation_attempted() && process_has_device())
    {
        // Only refused when there is something to refuse.
        // Asking whether the layer exists activates nothing, and a host without the Graphics Tools feature has no late
        // activation to perform -- so the request is the documented best-effort miss rather than the hazard, and it
        // must not fail a context that would simply have run unvalidated.
        ComPtr<ID3D12Debug> debug;
        if (SUCCEEDED(get_d3d12_configuration(CLSID_D3D12Debug, IID_PPV_ARGS(&debug))))
            return dx12_error(E_INVALIDARG, "the dx12 debug layer must be activated before this process creates its "
                                            "first device; ask for it on the first context instead");
    }

    if (config.activate_global_debug_layer)
        activate_global_debug_layer_once();

    // Before the device, and that is the whole constraint: the runtime decides at creation whether to carry the
    // bookkeeping, so arming it afterwards records nothing.
    if (config.enable_dred)
        enable_dred_once();

    ComPtr<IDXGIFactory4> factory;
    if (HRESULT hr = CreateDXGIFactory2(factory_flags, IID_PPV_ARGS(&factory)); FAILED(hr))
        return dx12_error(hr, "CreateDXGIFactory2 failed");

    auto const pin = read_adapter_pin();
    auto choice = config.adapter;
    if (choice == dx12_adapter::hardware_or_warp && pin == adapter_pin::hardware)
        choice = dx12_adapter::hardware;

    // The warp pin hides hardware from every request, an explicit `hardware` included, not only from hardware_or_warp.
    auto const hardware_hidden = pin == adapter_pin::warp || pin == adapter_pin::nothing;
    // The hardware pin hides WARP from every request in turn, an explicit `warp` included.
    auto const warp_hidden = pin == adapter_pin::hardware || pin == adapter_pin::nothing;
    ComPtr<IDXGIAdapter1> adapter;
    if (config.adapter_luid.has_value())
    {
        auto const luid = config.adapter_luid.value();
        auto const native = LUID{.LowPart = DWORD(luid & 0xFFFF'FFFFu), .HighPart = LONG(luid >> 32)};
        if (HRESULT hr = factory->EnumAdapterByLuid(native, IID_PPV_ARGS(&adapter)); FAILED(hr))
            return cc::error(cc::format("no adapter has the LUID {:016x} (hr=0x{:08X})", luid, u32(hr)));

        DXGI_ADAPTER_DESC1 desc = {};
        adapter->GetDesc1(&desc);
        auto const software = is_software_adapter(desc);
        if (software ? warp_hidden : hardware_hidden)
            return cc::error(cc::format("the adapter with the LUID {:016x} is hidden by SC_DX12_ADAPTER", luid));
    }
    else
    {
        auto const selector = sg::gpu_selector_from_environment();
        auto const search
            = hardware_hidden ? adapter_search_result{} : find_hardware_adapter(factory.Get(), adapter, selector, true);

        // Reported rather than worked around: the machine has a GPU that just reset, and creating this context on
        // a different one would hide that behind whatever goes wrong next.
        if (search.status == adapter_search::device_lost)
            return dx12_error(search.device_loss_hr, "the hardware adapter reports a device reset or removal; "
                                                     "something already running on this GPU took it down");

        if (choice != dx12_adapter::warp && search.status != adapter_search::found)
        {
            // Every adapter that matched is below sg's floor: said as it is, since a driver update may be all it takes.
            if (!search.refusal.empty() && !selector.empty())
                return cc::error(cc::format("SC_GPU='{}' matches no Direct3D 12 adapter sg can run on: {}", selector,
                                            search.refusal));
            if (!search.refusal.empty() && choice == dx12_adapter::hardware)
                return cc::error(cc::move(search.refusal));
            if (!search.refusal.empty())
                log_warp_fallback(search.refusal);
            // Never WARP in its place: a run that asked for one GPU must not report results from another.
            if (!selector.empty() && !hardware_hidden)
                return cc::error(cc::format("SC_GPU='{}' matches no Direct3D 12 hardware adapter; the hardware "
                                            "adapters are: {}",
                                            selector, hardware_adapter_names(factory.Get())));
            if (choice == dx12_adapter::hardware && hardware_hidden)
                return cc::error(cc::format("no Direct3D 12 capable hardware adapter found (SC_DX12_ADAPTER={} hides "
                                            "them)",
                                            pin == adapter_pin::warp ? "warp" : "none"));
            if (choice == dx12_adapter::hardware)
                return cc::error("no Direct3D 12 capable hardware adapter found");
            choice = dx12_adapter::warp;
        }
        if (choice == dx12_adapter::warp)
        {
            if (warp_hidden)
                return cc::error(cc::format("no WARP adapter (SC_DX12_ADAPTER={} hides it)",
                                            pin == adapter_pin::hardware ? "hardware" : "none"));
            if (HRESULT hr = factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)); FAILED(hr))
                return dx12_error(hr, "IDXGIFactory4::EnumWarpAdapter failed");
        }
    }

    // sg's own floor is 11_0; a caller may demand more, and never less.
    auto const feature_level
        = config.minimum_feature_level > D3D_FEATURE_LEVEL_11_0 ? config.minimum_feature_level : D3D_FEATURE_LEVEL_11_0;
    ComPtr<ID3D12Device> device;
    if (HRESULT hr = create_d3d12_device(adapter.Get(), feature_level, IID_PPV_ARGS(&device)); FAILED(hr))
        return dx12_error(hr, "D3D12CreateDevice failed");
    process_has_device() = true;

    if (auto const refusal = check_shader_model(device.Get(), adapter.Get()); refusal.has_value())
        return cc::error(refusal.value());

    D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ComPtr<ID3D12CommandQueue> queue;
    if (HRESULT hr = device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)); FAILED(hr))
        return dx12_error(hr, "ID3D12Device::CreateCommandQueue failed");
    // Named for DRED, whose breadcrumbs name the queue a list ran on.
    set_dx12_debug_name(queue.Get(), "sg direct");

    // Epoch system fences, both timelines on the direct queue.
    // The epoch fence gates resource reclamation; the submission fence tracks per-command-list completion.
    ComPtr<ID3D12Fence> epoch_fence;
    if (HRESULT hr = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&epoch_fence)); FAILED(hr))
        return dx12_error(hr, "ID3D12Device::CreateFence (epoch) failed");

    ComPtr<ID3D12Fence> submission_fence;
    if (HRESULT hr = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&submission_fence)); FAILED(hr))
        return dx12_error(hr, "ID3D12Device::CreateFence (submission) failed");

    // Query DXR support once; the raytracing build path gates on it (cmd.raytracing.is_supported()). A
    // failed query leaves the tier at NOT_SUPPORTED, which is the correct "no ray tracing" answer.
    D3D12_RAYTRACING_TIER raytracing_tier = D3D12_RAYTRACING_TIER_NOT_SUPPORTED;
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 options5 = {};
    if (!config.withhold_raytracing
        && SUCCEEDED(check_feature_support(device.Get(), D3D12_FEATURE_D3D12_OPTIONS5, &options5, sizeof(options5))))
        raytracing_tier = options5.RaytracingTier;

    // A failed query is an older runtime, which requires block-aligned sizes.
    D3D12_FEATURE_DATA_D3D12_OPTIONS8 options8 = {};
    auto const unaligned_block_textures
        = SUCCEEDED(check_feature_support(device.Get(), D3D12_FEATURE_D3D12_OPTIONS8, &options8, sizeof(options8)))
       && options8.UnalignedBlockTexturesSupported;

    // Of the image formats beyond the portable set, bgra8_unorm is the one whose typed UAV D3D12 leaves optional.
    auto bgra8 = D3D12_FEATURE_DATA_FORMAT_SUPPORT{.Format = DXGI_FORMAT_B8G8R8A8_UNORM};
    auto extended_image_formats
        = SUCCEEDED(check_feature_support(device.Get(), D3D12_FEATURE_FORMAT_SUPPORT, &bgra8, sizeof(bgra8)))
       && (bgra8.Support1 & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW) != 0;
    // The 16-bit normalized formats are asked one by one: a typed UAV store of each for extended_image_formats, a
    // typed UAV load of each for readwrite_norm16_image_formats, which TypedUAVLoadAdditionalFormats does not grant as
    // a group, and a sample of each for norm16_filtering.
    auto readwrite_norm16_image_formats = true;
    auto norm16_filtering = true;
    for (auto const format : {DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16_SNORM, DXGI_FORMAT_R16G16_UNORM,
                              DXGI_FORMAT_R16G16_SNORM, DXGI_FORMAT_R16G16B16A16_UNORM, DXGI_FORMAT_R16G16B16A16_SNORM})
    {
        auto support = D3D12_FEATURE_DATA_FORMAT_SUPPORT{.Format = format};
        auto const queried
            = SUCCEEDED(check_feature_support(device.Get(), D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)));
        if (!queried || (support.Support1 & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW) == 0
            || (support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) == 0)
            extended_image_formats = false;
        if (!queried || (support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD) == 0)
            readwrite_norm16_image_formats = false;
        if (!queried || (support.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE) == 0)
            norm16_filtering = false;
    }

    // A failed query is an older runtime, which has neither.
    D3D12_FEATURE_DATA_D3D12_OPTIONS4 options4 = {};
    auto const native_16bit_shader_ops
        = SUCCEEDED(check_feature_support(device.Get(), D3D12_FEATURE_D3D12_OPTIONS4, &options4, sizeof(options4)))
       && options4.Native16BitShaderOpsSupported;
    // A failed query is an older runtime, which sends a primitive to a layer from the geometry stage alone.
    D3D12_FEATURE_DATA_D3D12_OPTIONS options = {};
    auto const vertex_layer_output
        = SUCCEEDED(check_feature_support(device.Get(), D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options)))
       && options.VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation;
    D3D12_FEATURE_DATA_D3D12_OPTIONS1 options1 = {};
    auto const wave_ops
        = SUCCEEDED(check_feature_support(device.Get(), D3D12_FEATURE_D3D12_OPTIONS1, &options1, sizeof(options1)))
       && options1.WaveOps;
    // Shader Model 6.6, below the required 6.8, makes a buffer's 64-bit atomics part of `Int64ShaderOps`.
    auto const int64_shader_ops = options1.Int64ShaderOps != 0;
    // Workgroup memory's 64-bit atomics are optional, beside a buffer's
    D3D12_FEATURE_DATA_D3D12_OPTIONS9 options9 = {};
    auto const shared_int64_atomics
        = int64_shader_ops
       && SUCCEEDED(check_feature_support(device.Get(), D3D12_FEATURE_D3D12_OPTIONS9, &options9, sizeof(options9)))
       && options9.AtomicInt64OnGroupSharedSupported;

    // Every SM 6.9 device beside ray-tracing pipelines takes the reordering calls, whether or not it really reorders.
    // Shader Model 6.9 is the Agility SDK's alone, whose headers are the ones that name it.
#if SG_HAS_AGILITY
    auto sm69 = D3D12_FEATURE_DATA_SHADER_MODEL{.HighestShaderModel = D3D_SHADER_MODEL_6_9};
    auto const shader_execution_reordering
        = runs_agility_runtime() && raytracing_tier >= D3D12_RAYTRACING_TIER_1_0
       && SUCCEEDED(check_feature_support(device.Get(), D3D12_FEATURE_SHADER_MODEL, &sm69, sizeof(sm69)))
       && sm69.HighestShaderModel >= D3D_SHADER_MODEL_6_9;
    // DXR 1.2 brings micromaps, and the query flag that lets a ray query see them needs Shader Model 6.9 too.
    auto const opacity_micromap = shader_execution_reordering && raytracing_tier >= D3D12_RAYTRACING_TIER_1_2;
#else
    auto const shader_execution_reordering = false;
    auto const opacity_micromap = false;
#endif

    // The preview runtime's DXR operations: clustered geometry and partitioned TLAS, one cap for both.
    // Only its headers name the query, and only its experimental features make the runtime answer it.
#if SG_HAS_AGILITY_PREVIEW
    D3D12_FEATURE_DATA_D3D12_OPTIONS_RAYTRACING2 raytracing2 = {};
    auto clusters_and_ptlas = false;
    if (runs_raytracing_preview() && raytracing_tier >= D3D12_RAYTRACING_TIER_1_1)
    {
        auto const hr = check_feature_support(device.Get(), D3D12_FEATURE_D3D12_OPTIONS_RAYTRACING2, &raytracing2,
                                              sizeof(raytracing2));
        clusters_and_ptlas = SUCCEEDED(hr) && raytracing2.ClustersAndPTLASSupported;
        if (!clusters_and_ptlas)
            log_no_clusters_and_ptlas(hr);
    }
#else
    auto const clusters_and_ptlas = false;
#endif

    // Only the Agility SDK's runtime answers the query, and only where the whole of VRAM is CPU-visible.
#if SG_HAS_AGILITY
    D3D12_FEATURE_DATA_D3D12_OPTIONS16 options16 = {};
    auto const gpu_upload_heap
        = runs_agility_runtime()
       && SUCCEEDED(check_feature_support(device.Get(), D3D12_FEATURE_D3D12_OPTIONS16, &options16, sizeof(options16)))
       && options16.GPUUploadHeapSupported;
#else
    auto const gpu_upload_heap = false;
#endif

    auto ctx = std::make_shared<dx12_context>();
    ctx->set_adapter_info(describe_adapter(adapter.Get()));
    log_adapter(ctx->metrics.adapter());
    // IDXGIAdapter3 is where QueryVideoMemoryInfo lives; an older runtime leaves this null and the query then refuses.
    adapter.As(&ctx->_adapter);

    ctx->_factory = cc::move(factory);
    ctx->_device = cc::move(device);
    ctx->_queue = cc::move(queue);
    ctx->_raytracing_tier = raytracing_tier;
    ctx->_unaligned_block_textures = unaligned_block_textures;
    ctx->_extended_image_formats = extended_image_formats;
    // a read-write image of one needs its format first
    ctx->_readwrite_norm16_image_formats = readwrite_norm16_image_formats && extended_image_formats;
    ctx->_norm16_filtering = norm16_filtering;
    ctx->_native_16bit_shader_ops = native_16bit_shader_ops;
    ctx->_wave_ops = wave_ops;
    ctx->_int64_shader_ops = int64_shader_ops;
    ctx->_double_shader_ops = options.DoublePrecisionFloatShaderOps != 0;
    // tier 3 takes every view type unbounded; tier 2 caps a UAV range and a CBV range
    ctx->_unbounded_binding_arrays = options.ResourceBindingTier >= D3D12_RESOURCE_BINDING_TIER_3;
    ctx->_int64_atomics = int64_shader_ops;
    ctx->_shared_int64_atomics = shared_int64_atomics;
    ctx->_shader_execution_reordering = shader_execution_reordering;
    ctx->_opacity_micromap = opacity_micromap;
    ctx->_clusters_and_ptlas = clusters_and_ptlas;
    ctx->_gpu_upload_heap = gpu_upload_heap;
    if (opacity_micromap)
        mark_acceleration_structures();
    ctx->_vertex_layer_output = vertex_layer_output;
    D3D12_FEATURE_DATA_D3D12_OPTIONS3 options3 = {};
    ctx->_view_instancing
        = SUCCEEDED(check_feature_support(ctx->_device.Get(), D3D12_FEATURE_D3D12_OPTIONS3, &options3, sizeof(options3)))
       && options3.ViewInstancingTier != D3D12_VIEW_INSTANCING_TIER_NOT_SUPPORTED;
    D3D12_FEATURE_DATA_D3D12_OPTIONS7 options7 = {};
    ctx->_mesh_shader
        = SUCCEEDED(check_feature_support(ctx->_device.Get(), D3D12_FEATURE_D3D12_OPTIONS7, &options7, sizeof(options7)))
       && options7.MeshShaderTier != D3D12_MESH_SHADER_TIER_NOT_SUPPORTED;

    // One dispatch per argument record, no root-signature changes, so the signature takes no root signature.
    {
        auto const argument = D3D12_INDIRECT_ARGUMENT_DESC{.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH};
        auto const desc = D3D12_COMMAND_SIGNATURE_DESC{.ByteStride = UINT(sizeof(D3D12_DISPATCH_ARGUMENTS)),
                                                       .NumArgumentDescs = 1,
                                                       .pArgumentDescs = &argument};
        auto const hr = ctx->_device->CreateCommandSignature(&desc, nullptr, IID_PPV_ARGS(&ctx->_dispatch_signature));
        if (FAILED(hr))
            return dx12_error(hr, "ID3D12Device::CreateCommandSignature failed (indirect dispatch)");
    }
    // A draw's, which a polyfilled task stage's draw reads from what its scan wrote.
    {
        auto const argument = D3D12_INDIRECT_ARGUMENT_DESC{.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW};
        auto const desc = D3D12_COMMAND_SIGNATURE_DESC{.ByteStride = UINT(sizeof(D3D12_DRAW_ARGUMENTS)),
                                                       .NumArgumentDescs = 1,
                                                       .pArgumentDescs = &argument};
        auto const hr = ctx->_device->CreateCommandSignature(&desc, nullptr, IID_PPV_ARGS(&ctx->_draw_signature));
        if (FAILED(hr))
            return dx12_error(hr, "ID3D12Device::CreateCommandSignature failed (indirect draw)");
    }
    // The same for an indexed draw: `sg::draw_indexed_args` is `D3D12_DRAW_INDEXED_ARGUMENTS` field for field.
    {
        static_assert(sizeof(sg::draw_indexed_args) == sizeof(D3D12_DRAW_INDEXED_ARGUMENTS));
        auto const argument = D3D12_INDIRECT_ARGUMENT_DESC{.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED};
        auto const desc = D3D12_COMMAND_SIGNATURE_DESC{.ByteStride = UINT(sizeof(D3D12_DRAW_INDEXED_ARGUMENTS)),
                                                       .NumArgumentDescs = 1,
                                                       .pArgumentDescs = &argument};
        auto const hr = ctx->_device->CreateCommandSignature(&desc, nullptr, IID_PPV_ARGS(&ctx->_draw_indexed_signature));
        if (FAILED(hr))
            return dx12_error(hr, "ID3D12Device::CreateCommandSignature failed (indirect indexed draw)");
    }
    // And for a mesh draw: `sg::dispatch_args` is `D3D12_DISPATCH_MESH_ARGUMENTS` field for field.
    if (ctx->_mesh_shader)
    {
        static_assert(sizeof(sg::dispatch_args) == sizeof(D3D12_DISPATCH_MESH_ARGUMENTS));
        auto const argument = D3D12_INDIRECT_ARGUMENT_DESC{.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH};
        auto const desc = D3D12_COMMAND_SIGNATURE_DESC{.ByteStride = UINT(sizeof(D3D12_DISPATCH_MESH_ARGUMENTS)),
                                                       .NumArgumentDescs = 1,
                                                       .pArgumentDescs = &argument};
        auto const hr = ctx->_device->CreateCommandSignature(&desc, nullptr, IID_PPV_ARGS(&ctx->_draw_mesh_signature));
        if (FAILED(hr))
            return dx12_error(hr, "ID3D12Device::CreateCommandSignature failed (indirect mesh draw)");
    }

    ctx->_epoch_fence = cc::move(epoch_fence);
    ctx->_submission_fence = cc::move(submission_fence);

    // The completion signal waiter's three events; see the members.
    for (HANDLE* const event :
         {&ctx->_completion_submission_event, &ctx->_completion_epoch_event, &ctx->_completion_wake_event})
    {
        *event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (*event == nullptr)
            return cc::error("CreateEventW failed for a completion signal event");
    }

    // With the debug layer live, route validation messages through the context, so a listener can be set on it later.
    // Registered here rather than right after device creation: the callback needs the context to consult.
    //
    // Keyed on the layer actually being active, NOT on this context having asked for it: a context created after
    // something else activated it is validated all the same, and its messages belong on a listener rather than stderr.
    if (debug_layer_active())
        ctx->_message_callback_cookie = register_debug_callback(ctx->_device.Get(), ctx.get());

    // Completion timelines first: every copyable resource takes its groups from this pool at construction, so it
    // has to be live before anything can be created.
    ctx->_group_pool.initialize(ctx->_device.Get());

    // Bring up the inline transfer ring buffers; each system creates + maps its own heap (colocated
    // with its logic) off the now-populated device.
    ctx->_execution = config.execution;
    ctx->_builder_warmup.set_wanted(
        sg::wants_builder_warmup(config.builder_warmup, ctx->metrics.adapter(), ctx->supports_raytracing()));
    ctx->_withhold_binding_arrays = config.withhold_binding_arrays;
    ctx->_withhold_primitive_index = config.withhold_primitive_index;
    ctx->_native_dxil = config.native_dxil;
    ctx->_native_debug_info = sg::native_debug_info_from_environment(config.native_debug_info);
    CC_RETURN_IF_ERROR(ctx->_upload_inline.initialize(config.upload_ring_bytes));
    CC_RETURN_IF_ERROR(ctx->_download_inline.initialize(config.download_ring_bytes));

    // Async upload + download staging windows and copy actors; each creates its own copy queue +
    // completion fence.
    CC_RETURN_IF_ERROR(ctx->_upload_async.initialize(config.async_upload_window_bytes));
    CC_RETURN_IF_ERROR(ctx->_download_async.initialize(config.async_download_window_bytes));

    // The GPU-query heap pool; caches the direct queue's timestamp frequency (→ tick→seconds factor).
    CC_RETURN_IF_ERROR(ctx->_query_system.initialize());

    // The shader-visible descriptor heap binding_groups allocate their tables from.
    // Split into a per-epoch-reclaimed transient ring (the leading fraction) and a persistent bump region (the rest).
    CC_RETURN_IF_ERROR(ctx->_descriptor_heap.initialize(*ctx, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                                                        config.descriptor_heap_capacity,
                                                        config.descriptor_transient_fraction));

    // The separate shader-visible SAMPLER heap dynamic samplers are written into (same lifetime split).
    CC_RETURN_IF_ERROR(ctx->_sampler_heap.initialize(
        *ctx, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, config.sampler_heap_capacity, config.descriptor_transient_fraction));

    // Non-shader-visible RTV / DSV heaps render-target / depth-stencil views are created into.
    auto rtv_heap = dx12_cpu_descriptor_heap::create(*ctx, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, config.rtv_heap_capacity);
    CC_RETURN_IF_ERROR(rtv_heap);
    ctx->_rtv_heap = cc::move(rtv_heap.value());
    auto dsv_heap = dx12_cpu_descriptor_heap::create(*ctx, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, config.dsv_heap_capacity);
    CC_RETURN_IF_ERROR(dsv_heap);
    ctx->_dsv_heap = cc::move(dsv_heap.value());
    auto uav_clear_heap
        = dx12_cpu_descriptor_heap::create(*ctx, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, config.uav_clear_heap_capacity);
    CC_RETURN_IF_ERROR(uav_clear_heap);
    ctx->_uav_clear_heap = cc::move(uav_clear_heap.value());

    ctx->debug_windows().create();
    return context_handle(cc::move(ctx));
}
} // namespace sg
