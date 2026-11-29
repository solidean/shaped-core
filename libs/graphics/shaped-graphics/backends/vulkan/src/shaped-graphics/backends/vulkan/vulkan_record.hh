#pragma once

#include <clean-core/record/record.hh>
#include <shaped-graphics/backends/vulkan/vulkan_common.hh>

// What the backend records about transfers and command lists, one event per occurrence.
// Handles and timelines are recorded as numbers: a reader joins an upload to its signal and to the waits on it by `timeline` and `value`,
// and a list to its pool by `pool`.

namespace sg::backend::vulkan::rec
{
struct upload;
struct upload_signal;
struct list;
struct wait;

inline constexpr cc::rec::field upload_fields[] = {
    {.name = "resource", .type = cc::rec::type_code::u64_, .offset = 0, .size = 8},
    {.name = "timeline", .type = cc::rec::type_code::u64_, .offset = 8, .size = 8},
    {.name = "value", .type = cc::rec::type_code::u64_, .offset = 16, .size = 8},
    {.name = "bytes", .type = cc::rec::type_code::u64_, .offset = 24, .size = 8},
};
inline constexpr cc::rec::field upload_signal_fields[] = {
    {.name = "timeline", .type = cc::rec::type_code::u64_, .offset = 0, .size = 8},
    {.name = "value", .type = cc::rec::type_code::u64_, .offset = 8, .size = 8},
    {.name = "copied", .type = cc::rec::type_code::u64_, .offset = 16, .size = 8},
};
inline constexpr cc::rec::field list_fields[] = {
    {.name = "buffer", .type = cc::rec::type_code::u64_, .offset = 0, .size = 8},
    {.name = "pool", .type = cc::rec::type_code::u64_, .offset = 8, .size = 8},
    {.name = "detail", .type = cc::rec::type_code::u64_, .offset = 16, .size = 8},
};
inline constexpr cc::rec::field wait_fields[] = {
    {.name = "buffer", .type = cc::rec::type_code::u64_, .offset = 0, .size = 8},
    {.name = "timeline", .type = cc::rec::type_code::u64_, .offset = 8, .size = 8},
    {.name = "value", .type = cc::rec::type_code::u64_, .offset = 16, .size = 8},
    {.name = "reached", .type = cc::rec::type_code::u64_, .offset = 24, .size = 8},
};

/// A Vulkan handle or a pointer as the number a reader joins on; a non-dispatchable handle is a pointer in a 64-bit build.
template <class T>
[[nodiscard]] u64 id(T const* handle)
{
    return u64(reinterpret_cast<uintptr_t>(handle));
}
} // namespace sg::backend::vulkan::rec

/// An async upload enqueued: its destination, the timeline and value it completes on, and its size.
struct sg::backend::vulkan::rec::upload
{
    u64 resource = 0;
    u64 timeline = 0;
    u64 value = 0;
    u64 bytes = 0;
};

/// A completion value's signal queued on the upload queue; `copied` is 0 where no copy rides it, a skipped or settled job.
struct sg::backend::vulkan::rec::upload_signal
{
    u64 timeline = 0;
    u64 value = 0;
    u64 copied = 0;
};

/// A command list opened, dropped or submitted: its command buffer and the pool it records into.
/// `detail` is whether the pool was reused at open, and the submission token at submit.
struct sg::backend::vulkan::rec::list
{
    u64 buffer = 0;
    u64 pool = 0;
    u64 detail = 0;
};

/// One timeline value a submitted list waits on, and whether the host saw it reached already.
struct sg::backend::vulkan::rec::wait
{
    u64 buffer = 0;
    u64 timeline = 0;
    u64 value = 0;
    u64 reached = 0;
};

/// Records one of the events above, gated on the domain's `debug` level rather than on its values: off by default,
/// since on a vulkan test run they grow the compacted recording by about half.
/// `CC_LOG_LEVEL=debug`, or `cc::rec::find_domain("sg.vulkan")->set_enabled(cc::rec::level::debug, true)`, turns them on.
/// The payload is only built where the gate is open, since a wait's payload asks the semaphore.
#define SG_VK_RECORD(name_, fields_, ...)                                                                  \
    do                                                                                                     \
    {                                                                                                      \
        CC_REC_DEFINE_DESC(sg_vk_rec_desc_, ::cc::rec::event_kind::value, ::cc::rec::level::debug,         \
                           ::cc::rec::enable_bit_of(::cc::rec::level::debug), (name_), nullptr, (fields_), \
                           ::cc::u16(CC_ARRAY_COUNT_OF(fields_)), ::cc::u32(sizeof(__VA_ARGS__)));         \
        if (::cc::rec::is_recording(sg_vk_rec_desc_))                                                      \
            ::cc::rec::record_event(sg_vk_rec_desc_, (__VA_ARGS__));                                       \
    } while (false)
