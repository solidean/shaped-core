#pragma once

#include <clean-core/error/optional.hh>
#include <clean-core/string/string.hh>
#include <shaped-graphics/fwd.hh>

#include <compare> // std::strong_ordering, which the language requires for operator<=>

/// A vendor's own driver release, as its release notes number it: NVIDIA's 621.47 is major 621, minor 47.
/// Ordered, unlike `adapter_info::driver_version`, and the same number on every backend of one driver.
struct sg::driver_release
{
    u32 major = 0;
    u32 minor = 0;

    [[nodiscard]] constexpr auto operator<=>(driver_release const&) const = default;
};

/// Which GPU a context is actually running on.
///
/// Read it for a log line or a bug report, and to key anything the driver produced: a serialized pipeline blob is
/// only valid for the adapter and driver that wrote it, and nothing else in sg identifies those.

struct sg::adapter_info
{
    /// Human-readable, as the driver reports it — "NVIDIA GeForce RTX 4090", "Microsoft Basic Render Driver".
    cc::string name;

    /// PCI vendor and device ids, 0 where the backend cannot report them.
    u32 vendor_id = 0;
    u32 device_id = 0;

    /// The user-mode driver's version, formatted by the backend that read it.
    ///
    /// OPAQUE: compare it for equality, never parse or order it — dx12 and vulkan encode entirely different things,
    /// and a vendor is free to change its own encoding.
    /// Empty where the backend cannot report one, which must read as "unknown" rather than as a version.
    cc::string driver_version;
    /// Which driver this is, where the backend can tell: vulkan's `driverName`, such as "radv" or "NVIDIA".
    /// Empty elsewhere; on dx12 the vendor id is what tells the drivers apart.
    cc::string driver_name;
    /// The driver's own description of its build, where the backend reports one: vulkan's `driverInfo`, such as
    /// "Mesa 26.2.0-devel (git-5c65d4fc31)".
    /// Free text: match the prefix a known issue names, never parse it.
    cc::string driver_info;
    /// The vendor's release number, the one thing about a driver that may be ordered: a known driver bug's fix is keyed on it.
    /// Read for NVIDIA's hardware on dx12 and vulkan so far; absent elsewhere, which must read as unknown, never as old.
    cc::optional<driver_release> release;

    /// Memory physically on the card, as the adapter reports it.
    ///
    /// A property of the hardware, so it belongs here rather than with the live readings.
    /// **Never compare it against sg::gpu_memory_usage::budget_bytes as if they were the same scale.**
    /// The budget is what this process may use right now and shrinks as other processes take memory; this is what the
    /// board has.
    /// Reporting one as a fraction of the other is how a dashboard says a card is 20% full while the driver is paging.
    /// Absent where the backend cannot report it, and 0 is a real answer for an integrated GPU with no dedicated
    /// memory at all.
    cc::optional<i64> dedicated_video_memory_bytes;

    /// The adapter's locally unique id, the one key that names the same GPU to dx12, vulkan and an XR runtime alike.
    /// Valid only on this machine until it reboots, so never persist it.
    /// Its bytes are a Windows `LUID` read as a little-endian u64: `LowPart` low, `HighPart` high.
    /// Absent where the platform has no such id, which is everywhere but Windows.
    cc::optional<u64> luid;

    /// A software rasterizer rather than real hardware — WARP, lavapipe.
    /// On dx12 that is every adapter of Microsoft's vendor id, flagged as software or not.
    /// Its "driver" is the runtime, so a blob it produced is worth even less across machines than a real driver's.
    bool is_software = false;
};
