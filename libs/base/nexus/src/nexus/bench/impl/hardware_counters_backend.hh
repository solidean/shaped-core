#pragma once

#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/error/result.hh>
#include <clean-core/function/function_ref.hh>
#include <clean-core/string/string.hh>
#include <nexus/bench/hardware_counters.hh>

// Internal interface between the platform-agnostic front (hardware_counters.cc) and the per-OS backends (hardware_counters_{linux,windows,macos,none}.cc).
// Exactly one backend .cc is compiled, selected in CMake.
//
// The backend owns everything platform-specific: which counters the CPU exposes, their native names, and the actual measurement.
// The front owns the portable vocabulary — the descriptions, the default set, and the printing.
// The baseline (elapsed_nanoseconds, and reference_cycles where cheap) is the backend's job too, so it is always present regardless of PMU access.

namespace nx::bench::impl
{
/// One counter as the platform sees it: its logical id, the native name, and whether it is measurable now.
struct backend_counter
{
    hw_counter id;
    cc::string native_name; ///< empty means "no distinct native name" — the front falls back to a logical one
    bool available = false;
};

/// Enumerate what the current platform/CPU can measure right now.
/// Baseline counters are always included and available; a PMU counter appears with `available == false` when it is present but not readable.
cc::vector<backend_counter> backend_enumerate_counters();

/// Measure `counters` across a single invocation of `body`, returning one sample per requested counter in the same order.
/// Each sample is fully populated: id, native name, value, valid.
/// Baseline counters are always valid; a PMU counter degrades to `valid == false` when it cannot be read.
cc::vector<hw_counter_sample> backend_measure(cc::function_ref<void()> body, cc::span<hw_counter const> counters);

/// Between a call with true and its one with false, `backend_measure` may keep open what is dear to open for each measurement.
void backend_keep_session(bool on);

/// What `backend_measure_process` saw of a process run to its end.
struct backend_process_run
{
    cc::vector<hw_counter_sample> samples;
    int exit_code = -1;
};

/// Runs `command_line` as a child process to its end, in `directory` unless empty, and measures `counters` over every
/// thread of it; samples as `backend_measure` gives them.
/// An error where the process cannot be started, or where the platform cannot count another process.
cc::result<backend_process_run> backend_measure_process(cc::string_view command_line,
                                                        cc::string_view directory,
                                                        cc::span<hw_counter const> counters);

/// A one-line hint on how to make the PMU readable, or empty when there is nothing to say.
/// Non-empty exactly when this CPU has a PMU that the current process cannot read — missing privilege, missing setup, or a sandbox —
/// or cannot read all of: on Windows, an event this CPU needs registered that the kernel refused.
/// Empty when the PMU is readable, even if some individual counter lacks a source, and empty when the platform has no PMU at all.
cc::string backend_setup_hint();

/// The portable fallback name for a counter, used when a backend has no distinct native name to report.
/// Defined by the front so every backend spells the baseline counters the same way.
cc::string_view logical_counter_name(hw_counter c);

/// Emit a one-time warning — process-wide and thread-safe — that full hardware counters are unavailable, and how to enable them.
/// A backend calls this the first time a requested PMU counter degrades, and it is a no-op afterwards.
/// `platform_hint` is appended so each OS can point at its own setup step.
void warn_pmu_unavailable_once(cc::string_view platform_hint);
} // namespace nx::bench::impl
