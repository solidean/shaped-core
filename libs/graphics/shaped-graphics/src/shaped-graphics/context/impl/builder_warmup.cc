#include <clean-core/common/log.hh>
#include <clean-core/platform/environment.hh>
#include <shaped-graphics/context/adapter_info.hh>
#include <shaped-graphics/context/impl/builder_warmup.hh>

namespace sg
{
namespace
{
constexpr u32 k_intel_vendor_id = 0x8086;

/// What `SC_SG_AS_WARMUP` asks of this process, where it asks anything.
[[nodiscard]] cc::optional<bool> builder_warmup_from_environment()
{
    auto const value = cc::environment_variable("SC_SG_AS_WARMUP");
    if (!value.has_value())
        return {};
    if (value.value() == "on")
        return true;
    if (value.value() == "off")
        return false;
    CC_LOG_WARNING("SC_SG_AS_WARMUP='{}' is ignored: the accepted values are 'on' and 'off'", value.value());
    return {};
}
} // namespace
} // namespace sg

bool sg::wants_builder_warmup(builder_warmup configured, adapter_info const& adapter, bool hardware_ray_tracing)
{
    if (!hardware_ray_tracing || adapter.is_software || !CC_HAS_THREADS)
        return false;
    switch (configured)
    {
    case builder_warmup::always:
        return true;
    case builder_warmup::never:
        return false;
    case builder_warmup::automatic:
        break;
    }
    return builder_warmup_from_environment().value_or(adapter.vendor_id == k_intel_vendor_id);
}

void sg::impl::builder_warmup_thread::start(cc::unique_function<void()> body)
{
    if (!_wanted || _started.exchange(true))
        return;
    _thread.lock([&](cc::native_thread& thread)
                 { thread = cc::native_thread::start(cc::move(body), {.name = "sg-bvh-warmup"}); });
}

void sg::impl::builder_warmup_thread::join()
{
    auto thread = _thread.lock([](cc::native_thread& t) { return cc::move(t); });
    if (thread.joinable())
        thread.join();
}
