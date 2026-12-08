#include <clean-core/common/log.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/thread/atomic.hh>
#include <clean-core/thread/mutex.hh>
#include <nvsdk_ngx_helpers.h>
#include <nvsdk_ngx_helpers_dlssd_d3d.h>
#include <shaped-graphics/all.hh>
#include <shaped-graphics/backends/dx12/dx12_context.hh>
#include <shaped-graphics/backends/dx12/dx12_native_scope.hh>
#include <shaped-rendering/impl/dlss_ngx.hh>

// Ray Reconstruction over NGX, on dx12.
//
// The whole of NVIDIA's SDK is confined to this file: `dlss_ngx.hh` is the seam, and `dlss_null.cc` is the same seam
// for a build that never fetched it.
//
// Every resource NGX touches is named to `dx12_native_scope` first, which is what makes this legal rather than merely
// working: sg cannot see into NGX, so the accesses are declared and sg emits the barriers before the call.
// Closing the scope forgets the list's bind state, because NGX sets its own descriptor heaps and root signature.
//
// `nvsdk_ngx.h`: "Methods in this library are NOT thread safe."
// So every NGX call below runs under `ngx()`'s lock, and a native scope is opened before taking it, never inside.

namespace sr::impl
{
struct dlss_instance
{
    ID3D12Device* device = nullptr;

    /// From `GetCapabilityParameters`, read at open and destroyed at the last close; never written to.
    NVSDK_NGX_Parameter* capabilities = nullptr;

    /// How many `dlss_open` calls this record answers; the last `dlss_close` shuts NGX down.
    int opens = 0;

    /// Set by that last close, after which a stream still holding the record must not call NGX.
    bool closed = false;
    /// The streams created under it and not released yet, which the last close releases before it shuts NGX down:
    /// a feature still alive at `Shutdown1` keeps NGX's reference to the device,
    /// which NGX's library then drops at process exit under the loader lock, where the driver never returns.
    cc::vector<dlss_stream*> live;
    /// The streams no history holds, made ahead or handed back, which a call for their size takes instead of making one; a subset of `live`.
    cc::vector<dlss_stream*> cached;
    /// Ticks once per stream made, evaluated or handed back, which is what `dlss_stream::touched` reads.
    u64 clock = 0;
};

namespace
{
namespace dx12 = sg::backend::dx12;

/// The project NGX is initialized under.
///
/// A project id rather than an application id: NVIDIA assigns those per shipping title, and a library has none.
/// It must be a GUID — NGX rejects anything else with `FAIL_InvalidParameter`, which is a generic enough code to cost
/// an afternoon — and it must be stable, since NGX keys its per-application settings and OTA model updates on it.
constexpr char const* k_project_id = "2438efd4-b2f3-4abb-aad5-1a97899e0bd4";
constexpr char const* k_engine_version = "0.1";

/// A probe's answer for one adapter.
struct probed_adapter
{
    u64 luid = 0;
    bool available = false;
};

/// Everything process-wide, under the one lock every NGX call takes.
struct ngx_state
{
    cc::vector<std::shared_ptr<dlss_instance>> open;
    cc::vector<probed_adapter> probed;
};

cc::mutex<ngx_state>& ngx()
{
    static auto s = cc::mutex<ngx_state>();
    return s;
}


[[nodiscard]] ID3D12Device* device_of(sg::context const& ctx)
{
    auto* const dx = dynamic_cast<dx12::dx12_context const*>(&ctx);
    if (dx == nullptr || !dx->_device)
        return nullptr; // another backend; a vendor member needs the native scope dx12 has
    return dx->_device.Get();
}

[[nodiscard]] u64 luid_of(ID3D12Device* device)
{
    auto const luid = device->GetAdapterLuid();
    return (u64(u32(luid.HighPart)) << 32) | u64(luid.LowPart);
}

/// `NVSDK_NGX_D3D12_Init` for `device`; false when NGX would not start, which is logged.
[[nodiscard]] bool init_locked(ID3D12Device* device)
{
    // An undocumented switch the driver's NGX core reads, which turns NGX's updater off.
    // Without it, each init starts a dozen or more `nvngx_update.exe` that fetch newer feature libraries and outlive the process;
    // the library beside the binary is the one used either way.
    // Set through Win32 rather than the CRT, whose table another thread may be reading; a value the user set is kept.
    if (GetEnvironmentVariableW(L"__NGX_DISABLE_UPDATER", nullptr, 0) == 0)
        (void)SetEnvironmentVariableW(L"__NGX_DISABLE_UPDATER", L"1");
    auto const init = NVSDK_NGX_D3D12_Init_with_ProjectID(k_project_id, NVSDK_NGX_ENGINE_TYPE_CUSTOM, k_engine_version,
                                                          L".", device);
    if (NVSDK_NGX_FAILED(init))
    {
        // Not an error: a machine without an RTX adapter, or without the runtime beside the binary, lands here and is
        // told `unsupported` exactly as a machine with no SDK is.
        CC_LOG_INFO("dlss: NGX did not initialize ({:#x}); Ray Reconstruction is unavailable", u32(init));
        return false;
    }
    return true;
}

/// Whether `capabilities` says this driver and adapter can run Ray Reconstruction, logging why not when not.
[[nodiscard]] bool reads_available(NVSDK_NGX_Parameter* capabilities)
{
    auto supported = 0;
    if (NVSDK_NGX_SUCCEED(capabilities->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_Available, &supported))
        && supported != 0)
        return true;

    // The driver says which half is missing, and it is worth repeating: "no DLSS" and "your driver is too old for this
    // SDK" are different problems with the same symptom.
    auto needs_driver = 0;
    (void)capabilities->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_NeedsUpdatedDriver, &needs_driver);
    if (needs_driver != 0)
    {
        auto major = 0u;
        auto minor = 0u;
        (void)capabilities->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_MinDriverVersionMajor, &major);
        (void)capabilities->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_MinDriverVersionMinor, &minor);
        CC_LOG_INFO("dlss: Ray Reconstruction needs driver {}.{} or newer", major, minor);
    }
    else
    {
        CC_LOG_INFO("dlss: this adapter does not support Ray Reconstruction");
    }
    return false;
}

/// Opens NGX, reads availability, and shuts it down again.
/// Only for a device no record is open for, since `Shutdown1` would close that record's instance too.
[[nodiscard]] bool probe_locked(ID3D12Device* device)
{
    if (!init_locked(device))
        return false;

    auto available = false;
    NVSDK_NGX_Parameter* capabilities = nullptr;
    if (NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D12_GetCapabilityParameters(&capabilities)) && capabilities != nullptr)
    {
        available = reads_available(capabilities);
        (void)NVSDK_NGX_D3D12_DestroyParameters(capabilities);
    }
    else
    {
        CC_LOG_INFO("dlss: NGX has no capability parameters; Ray Reconstruction is unavailable");
    }

    (void)NVSDK_NGX_D3D12_Shutdown1(device);
    return available;
}

[[nodiscard]] NVSDK_NGX_PerfQuality_Value quality_of(denoise_quality quality)
{
    // Ray Reconstruction at a 1:1 render scale still reads these, since the preset also selects the network.
    switch (quality)
    {
    case denoise_quality::fast:
        return NVSDK_NGX_PerfQuality_Value_MaxPerf;
    case denoise_quality::balanced:
        return NVSDK_NGX_PerfQuality_Value_Balanced;
    case denoise_quality::best:
        return NVSDK_NGX_PerfQuality_Value_MaxQuality;
    }
    return NVSDK_NGX_PerfQuality_Value_Balanced;
}

/// Releases `stream`'s feature and parameter map, and forgets it, under `ngx()`'s lock; the caller deletes it.
void release_locked(dlss_stream* stream);

/// One declared access, for the scope that brackets the NGX call.
[[nodiscard]] dx12::native_texture_access read_access(sg::texture_2d const& t)
{
    return {.texture = t.raw(), .access = sg::access_flag::shader_read, .stages = sg::pipeline_stage_flag::compute};
}
} // namespace

bool dlss_is_available(sg::context const& ctx)
{
    auto* const device = device_of(ctx);
    if (device == nullptr)
        return false;

    return ngx().lock(
        [&](ngx_state& s)
        {
            for (auto const& i : s.open)
                if (i->device == device)
                    return true;

            auto const luid = luid_of(device);
            for (auto const& p : s.probed)
                if (p.luid == luid)
                    return p.available;

            auto const available = probe_locked(device);
            s.probed.push_back({.luid = luid, .available = available});
            return available;
        });
}

std::shared_ptr<dlss_instance> dlss_open(sg::context& ctx)
{
    auto* const device = device_of(ctx);
    if (device == nullptr)
        return nullptr;

    return ngx().lock(
        [&](ngx_state& s) -> std::shared_ptr<dlss_instance>
        {
            for (auto const& i : s.open)
            {
                if (i->device == device)
                {
                    ++i->opens;
                    return i;
                }
            }

            if (!init_locked(device))
                return nullptr;

            NVSDK_NGX_Parameter* capabilities = nullptr;
            if (NVSDK_NGX_FAILED(NVSDK_NGX_D3D12_GetCapabilityParameters(&capabilities)) || capabilities == nullptr)
            {
                CC_LOG_INFO("dlss: NGX has no capability parameters; Ray Reconstruction is unavailable");
                (void)NVSDK_NGX_D3D12_Shutdown1(device);
                return nullptr;
            }
            if (!reads_available(capabilities))
            {
                (void)NVSDK_NGX_D3D12_DestroyParameters(capabilities);
                (void)NVSDK_NGX_D3D12_Shutdown1(device);
                return nullptr;
            }

            auto instance = std::make_shared<dlss_instance>();
            instance->device = device;
            instance->capabilities = capabilities;
            instance->opens = 1;
            s.open.push_back(instance);
            return instance;
        });
}

void dlss_close(std::shared_ptr<dlss_instance> const& instance)
{
    if (instance == nullptr)
        return;

    ngx().lock(
        [&](ngx_state& s)
        {
            CC_ASSERT(!instance->closed && instance->opens > 0, "a DLSS instance was closed more often than opened");
            if (--instance->opens > 0)
                return;

            // Every frame that evaluated them is done, the close waiting for its routine's last epoch to retire.
            // A history still holding one deletes it when it lets go; the cache's own are deleted here.
            while (!instance->live.empty())
                release_locked(instance->live.back());
            for (auto* const stream : instance->cached)
                delete stream;
            instance->cached.clear();
            (void)NVSDK_NGX_D3D12_DestroyParameters(instance->capabilities);
            instance->capabilities = nullptr;
            (void)NVSDK_NGX_D3D12_Shutdown1(instance->device);
            instance->closed = true;

            for (auto i = s.open.size() - 1; i >= 0; --i)
                if (s.open[i] == instance)
                    s.open.remove_at(i);
        });
}

namespace
{
/// The cache's capacity, in features no history holds.
/// Two output sizes of four render scales each, so a resize and a resize back both find theirs.
constexpr isize k_cached_streams = 8;

/// The evaluations after which a feature counts as one a stream settled on rather than one a window drag passed through.
constexpr u64 k_settled_frames = 60;

/// Makes one stream for `size`, its initialization recorded onto `list`; null when NGX refused, which is logged.
/// Under `ngx()`'s lock.
[[nodiscard]] dlss_stream* make_stream_locked(ID3D12GraphicsCommandList* list,
                                              std::shared_ptr<dlss_instance> const& instance,
                                              dlss_feature_size const& size)
{
    auto create = NVSDK_NGX_DLSSD_Create_Params{};
    create.InDenoiseMode = NVSDK_NGX_DLSS_Denoise_Mode_DLUnified;

    // Our roughness is its own texture rather than packed into the normals' alpha, which is what the tracer writes.
    create.InRoughnessMode = NVSDK_NGX_DLSS_Roughness_Mode_Unpacked;

    // Linear view depth, which is what the depth guide holds — the raygen has no hardware depth buffer to hand over.
    create.InUseHWDepth = NVSDK_NGX_DLSS_Depth_Type_Linear;

    create.InWidth = u32(size.input_extent[0]);
    create.InHeight = u32(size.input_extent[1]);
    create.InTargetWidth = u32(size.output_extent[0]);
    create.InTargetHeight = u32(size.output_extent[1]);
    create.InPerfQualityValue = quality_of(size.quality);

    auto flags = int(NVSDK_NGX_DLSS_Feature_Flags_None);
    if (size.hdr)
        flags |= NVSDK_NGX_DLSS_Feature_Flags_IsHDR;

    // No MVJittered: `reconstruct_guide::motion` is measured from where the jittered sample was traced, so it carries
    // no jitter offset, and a still camera reports zero.
    create.InFeatureCreateFlags = flags;

    NVSDK_NGX_Parameter* params = nullptr;
    if (NVSDK_NGX_FAILED(NVSDK_NGX_D3D12_AllocateParameters(&params)) || params == nullptr)
    {
        CC_LOG_WARNING("dlss: could not allocate a parameter map for a Ray Reconstruction stream");
        return nullptr;
    }
    NVSDK_NGX_Handle* handle = nullptr;
    auto const created = NGX_D3D12_CREATE_DLSSD_EXT(list, 1, 1, &handle, params, &create);
    if (NVSDK_NGX_FAILED(created))
    {
        (void)NVSDK_NGX_D3D12_DestroyParameters(params);
        CC_LOG_WARNING("dlss: could not create the Ray Reconstruction feature ({:#x})", u32(created));
        return nullptr;
    }
    auto* const stream = new dlss_stream{.feature = handle,
                                         .params = params,
                                         .instance = instance,
                                         .size = size,
                                         .touched = ++instance->clock};
    instance->live.push_back(stream);
    return stream;
}

void release_locked(dlss_stream* stream)
{
    auto& live = stream->instance->live;
    for (auto i = live.size() - 1; i >= 0; --i)
        if (live[i] == stream)
            live.remove_at(i);
    (void)NVSDK_NGX_D3D12_ReleaseFeature(static_cast<NVSDK_NGX_Handle*>(stream->feature));
    (void)NVSDK_NGX_D3D12_DestroyParameters(static_cast<NVSDK_NGX_Parameter*>(stream->params));
    stream->released->store(true);
}

/// Takes a cached stream for `size` the history of `lineage` may have out of the cache, or null where it holds none, under `ngx()`'s lock:
/// one that history used itself first, then one no evaluation ran on.
[[nodiscard]] dlss_stream* take_cached_locked(dlss_instance& instance, dlss_feature_size const& size, u64 lineage)
{
    auto found = isize(-1);
    for (auto i = instance.cached.size() - 1; i >= 0; --i)
    {
        auto const* const c = instance.cached[i];
        if (c->size != size)
            continue;
        if (c->lineage == lineage)
        {
            found = i;
            break;
        }
        if (c->frames_used == 0 && found < 0)
            found = i;
    }
    if (found < 0)
        return nullptr;
    auto* const stream = instance.cached[found];
    instance.cached.remove_at(found);
    // A parameter map keeps every value an evaluation set, and evaluate sets some only where its call has them,
    // the specular hit distance and its matrices: the stream gets a fresh one, or its last user's values ride into these calls.
    NVSDK_NGX_Parameter* params = nullptr;
    if (NVSDK_NGX_SUCCEED(NVSDK_NGX_D3D12_AllocateParameters(&params)) && params != nullptr)
    {
        (void)NVSDK_NGX_D3D12_DestroyParameters(static_cast<NVSDK_NGX_Parameter*>(stream->params));
        stream->params = params;
    }
    return stream;
}

/// Releases the cached streams past the capacity: the barely used ones first, the oldest of them first,
/// then the settled ones that ran the fewest evaluations; under `ngx()`'s lock.
void evict_locked(dlss_instance& instance)
{
    while (instance.cached.size() > k_cached_streams)
    {
        auto victim = isize(0);
        auto const better = [&](dlss_stream const* a, dlss_stream const* b)
        {
            auto const a_passing = a->frames_used < k_settled_frames;
            auto const b_passing = b->frames_used < k_settled_frames;
            if (a_passing != b_passing)
                return a_passing;
            return a_passing ? a->touched < b->touched : a->frames_used < b->frames_used;
        };
        for (auto i = isize(1); i < instance.cached.size(); ++i)
            if (better(instance.cached[i], instance.cached[victim]))
                victim = i;
        auto* const stream = instance.cached[victim];
        instance.cached.remove_at(victim);
        release_locked(stream);
        delete stream;
    }
}
} // namespace

dlss_stream* dlss_take_stream(sg::command_list& cmd,
                              std::shared_ptr<dlss_instance> const& instance,
                              dlss_feature_size const& size,
                              u64 lineage)
{
    if (instance == nullptr)
        return nullptr;
    auto* const cached = ngx().lock(
        [&](ngx_state&) { return instance->closed ? nullptr : take_cached_locked(*instance, size, lineage); });
    if (cached != nullptr)
    {
        cached->lineage = lineage;
        return cached;
    }

    // No resources: creation reads none, and the scope is opened for the command list and the bind-state reset alone.
    // Opened before the lock, never inside it, as every native scope here is.
    auto const native = dx12::dx12_native_scope::open(cmd, {});
    CC_ASSERT(native.device() == instance->device, "a DLSS stream was created on another device than its instance");
    return ngx().lock(
        [&](ngx_state&) -> dlss_stream*
        {
            if (instance->closed)
            {
                CC_LOG_ERROR("dlss: a stream was created on an instance already closed");
                return nullptr;
            }
            // made ahead while the scope opened
            auto* const stream = take_cached_locked(*instance, size, lineage);
            auto* const taken = stream != nullptr ? stream : make_stream_locked(native.list(), instance, size);
            if (taken != nullptr)
                taken->lineage = lineage;
            return taken;
        });
}

void dlss_return_stream(dlss_stream* stream)
{
    if (stream == nullptr)
        return;
    auto const kept = ngx().lock(
        [&](ngx_state&)
        {
            // The last close released it already, and its instance has no cache left to keep it in.
            if (stream->instance->closed)
                return false;
            stream->touched = ++stream->instance->clock;
            stream->instance->cached.push_back(stream);
            evict_locked(*stream->instance);
            return true;
        });
    if (!kept)
        delete stream;
}

void dlss_make_ahead(sg::context& ctx,
                     std::shared_ptr<dlss_instance> const& instance,
                     cc::span<dlss_feature_size const> sizes)
{
    auto* const device = device_of(ctx);
    if (instance == nullptr || device == nullptr || sizes.empty())
        return;
    auto queue = Microsoft::WRL::ComPtr<ID3D12CommandQueue>();
    auto allocator = Microsoft::WRL::ComPtr<ID3D12CommandAllocator>();
    auto list = Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList>();
    auto fence = Microsoft::WRL::ComPtr<ID3D12Fence>();
    auto const queue_desc = D3D12_COMMAND_QUEUE_DESC{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
    if (FAILED(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)))
        || FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)))
        || FAILED(
            device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)))
        || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))))
    {
        CC_LOG_WARNING("dlss: no queue to make features ahead on");
        return;
    }

    // A size the cache holds a stream of no evaluation ran on needs no other; one a history used is that history's alone.
    auto const made = ngx().lock(
        [&](ngx_state&)
        {
            auto out = cc::vector<dlss_stream*>();
            if (instance->closed)
                return out;
            for (auto const& size : sizes)
            {
                auto known = false;
                for (auto const* const s : instance->cached)
                    known = known || (s->size == size && s->frames_used == 0);
                for (auto const* const s : out)
                    known = known || s->size == size;
                if (known)
                    continue;
                if (auto* const stream = make_stream_locked(list.Get(), instance, size))
                    out.push_back(stream);
            }
            return out;
        });

    // Waited out here rather than handed to a frame: nothing reads these until they are cached, and they are cached once done.
    // Should the wait fail, as on a lost device, the GPU may still use them: they stay live, and the last close releases them.
    auto const executed = SUCCEEDED(list->Close());
    if (executed)
    {
        ID3D12CommandList* const lists[] = {list.Get()};
        queue->ExecuteCommandLists(1, lists);
    }
    auto const done
        = executed && SUCCEEDED(queue->Signal(fence.Get(), 1)) && SUCCEEDED(fence->SetEventOnCompletion(1, nullptr));
    ngx().lock(
        [&](ngx_state&)
        {
            if (!done || instance->closed)
                return;
            for (auto* const stream : made)
                stream->instance->cached.push_back(stream);
            evict_locked(*instance);
        });
    if (!made.empty())
        CC_LOG_INFO("dlss: {} Ray Reconstruction feature(s) made ahead", made.size());
}

bool dlss_is_cached(sg::context const& ctx, void const* stream)
{
    auto* const device = device_of(ctx);
    return ngx().lock(
        [&](ngx_state& s)
        {
            for (auto const& i : s.open)
                if (i->device == device)
                    for (auto const* const c : i->cached)
                        if (c == stream)
                            return true;
            return false;
        });
}

void const* dlss_cached_stream(sg::context const& ctx, dlss_feature_size const& size)
{
    auto* const device = device_of(ctx);
    return ngx().lock(
        [&](ngx_state& s) -> void const*
        {
            for (auto const& i : s.open)
                if (i->device == device)
                    for (auto k = i->cached.size() - 1; k >= 0; --k)
                        if (i->cached[k]->size == size)
                            return i->cached[k];
            return nullptr;
        });
}

int dlss_cached_count(sg::context const& ctx)
{
    auto* const device = device_of(ctx);
    return ngx().lock(
        [&](ngx_state& s)
        {
            for (auto const& i : s.open)
                if (i->device == device)
                    return int(i->cached.size());
            return 0;
        });
}

void dlss_release_stream(dlss_stream* stream)
{
    if (stream == nullptr)
        return;

    ngx().lock(
        [&](ngx_state&)
        {
            // The last close released it already, before it shut NGX down, and calling in now would be a call into a closed instance.
            if (!stream->instance->closed)
                release_locked(stream);
        });

    delete stream;
}

int dlss_open_count(sg::context const& ctx)
{
    auto* const device = device_of(ctx);
    return ngx().lock(
        [&](ngx_state& s)
        {
            for (auto const& i : s.open)
                if (i->device == device)
                    return i->opens;
            return 0;
        });
}


bool dlss_evaluate(sg::command_list& cmd, dlss_stream& stream, dlss_eval_desc const& desc)
{
    // Everything NGX reads, plus the one thing it writes.
    // Declaring them is the whole contract of a native scope: sg cannot see the call, so under-declaring here is a
    // barrier that never happens and a result that is wrong on some machines and fine on others.
    auto textures = cc::vector<dx12::native_texture_access>{
        read_access(desc.color),
        read_access(desc.albedo),
        read_access(desc.specular_albedo),
        read_access(desc.normal),
        read_access(desc.roughness),
        read_access(desc.depth),
        read_access(desc.motion),
        {.texture = desc.output.raw(), .access = sg::access_flag::shader_write, .stages = sg::pipeline_stage_flag::compute},
    };
    auto const has_hit_distance = desc.specular_hit_distance.raw() != nullptr;
    if (has_hit_distance)
        textures.push_back(read_access(desc.specular_hit_distance));

    auto const native = dx12::dx12_native_scope::open(cmd, textures);

    auto eval = NVSDK_NGX_D3D12_DLSSD_Eval_Params{};
    eval.pInColor = native.resource(desc.color.raw());
    eval.pInOutput = native.resource(desc.output.raw());
    eval.pInDepth = native.resource(desc.depth.raw());
    eval.pInMotionVectors = native.resource(desc.motion.raw());
    eval.pInDiffuseAlbedo = native.resource(desc.albedo.raw());
    eval.pInSpecularAlbedo = native.resource(desc.specular_albedo.raw());
    eval.pInNormals = native.resource(desc.normal.raw());
    eval.pInRoughness = native.resource(desc.roughness.raw());

    // NGX reads the matrices only beside the hit distance, as plain float[16]; tg's layout is the row-vector one D3D's is.
    auto world_to_view = desc.world_to_view;
    auto view_to_clip = desc.view_to_clip;
    if (has_hit_distance)
    {
        eval.pInSpecularHitDistance = native.resource(desc.specular_hit_distance.raw());
        eval.pInWorldToViewMatrix = &world_to_view[0, 0];
        eval.pInViewToClipMatrix = &view_to_clip[0, 0];
    }

    // sr's jitter is where the sample lies; NGX's offset is the one that moves it back to the pixel centre.
    // dlss-rr-jitter-test's sign comparison is what settles it: 0.046 against 0.242 the other way, on an RTX 5070 Ti.
    eval.InJitterOffsetX = -desc.jitter[0];
    eval.InJitterOffsetY = -desc.jitter[1];
    eval.InReset = desc.reset ? 1 : 0;

    // In input pixels, as NGX wants, but NGX's vector points from this frame back to the last: the guide's, negated, as FSR's and MetalFX's are.
    // dlss-rr-jitter-test's motion comparison settles it: 0.067 against 0.152 with the guide passed through, on a laptop RTX 5070.
    eval.InMVScaleX = -1.0f;
    eval.InMVScaleY = -1.0f;

    // The whole image; sub-rects are for a caller rendering into a corner of a larger target, which sv never does.
    eval.InRenderSubrectDimensions = {u32(desc.color.width()), u32(desc.color.height())};

    // The scalar rather than the exposure TEXTURE, which is for a caller whose exposure is computed on the GPU.
    // NVIDIA's helper reads 0 as "unset" and substitutes 1, so a caller that never sets one lands where it would
    // anyway — but the zero would be OUR default rather than theirs, and that is the bug this replaced.
    eval.InPreExposure = desc.exposure;

    return ngx().lock(
        [&](ngx_state&)
        {
            if (stream.instance->closed)
            {
                CC_LOG_ERROR("dlss: a stream was evaluated on an instance already closed");
                return false;
            }

            ++stream.frames_used;
            stream.touched = ++stream.instance->clock;
            auto const evaluated
                = NGX_D3D12_EVALUATE_DLSSD_EXT(native.list(), static_cast<NVSDK_NGX_Handle*>(stream.feature),
                                               static_cast<NVSDK_NGX_Parameter*>(stream.params), &eval);
            if (NVSDK_NGX_FAILED(evaluated))
            {
                CC_LOG_WARNING("dlss: Ray Reconstruction evaluation failed ({:#x})", u32(evaluated));
                return false;
            }
            return true;
        });
}
} // namespace sr::impl
