# Profiling

Measuring what code actually cost when it ran — not what it might do.
Back to [guides](_index.md).

This is the dynamic counterpart to [disassembly.md](disassembly.md): that guide reads the *static* codegen the optimizer emitted.
This one measures the *runtime* cost the CPU actually spent.
More profiling tooling will land here over time; today it covers hardware performance counters.

## Hardware performance counters

The CPU keeps counters for events the instruction stream hides: instructions retired, branch mispredictions, cache misses.
A `mov` that misses to DRAM and one that hits L1 read identically in the disassembly but differ by hundreds of cycles — only a counter shows that.
`nx::bench` reads these around a single call, miniperf-style.

### The API

`#include <nexus/bench/bench.hh>`, namespace `nx::bench`.

```cpp
// Measure the default counter set across ONE invocation of the body (it does not loop for you).
auto const m = nx::bench::measure_hw_counters([&] { work(); });

// Pull a counter out; nullopt if it was not requested or could not be read this run.
if (auto const ins = m.value_of(nx::bench::hw_counter::instructions_retired); ins.has_value())
    cc::println("retired {} instructions", ins.value());

// Or pass a config: override the counter set (order matters — see the PMC budget below), and/or ask for
// every counter to be measured even when they exceed the budget (measure_all re-runs the body over subsets).
auto const m2 = nx::bench::measure_hw_counters([&] { work(); }, {
    .counters = cc::vector<nx::bench::hw_counter>{
        nx::bench::hw_counter::instructions_retired,
        nx::bench::hw_counter::cache_llc_misses,
    },
    .measure_all = true, // body must be repeatable/deterministic; it runs once per pass
});
```

The counters (`hw_counter`): the baseline `elapsed_nanoseconds` and `reference_cycles`, and the PMU's.
Those are `instructions_retired`, `core_cycles`, `branch_instructions`, `branch_misses`, `cache_l1d_accesses`, `cache_l1d_misses`, `cache_llc_references` and `cache_llc_misses`.
`core_cycles` follows frequency scaling and `reference_cycles` does not, so their ratio is the clock the core ran at against the reference.
The default set is all of them, `cache_l1d_accesses` last: a single pass over the PMC budget drops it first, and `measure_all` gets it back.

**Instructions retired is the counter to compare by on a loaded machine.**
It counts what the code did, not how long the core took, so it repeats run to run while wall time and cycles move with whatever else runs.
Cycles, IPC and miss rates are comparable within one run, side by side.

The call is **best-effort and never fails as a whole**, which is the contract [hardware_counters.hh](../../libs/base/nexus/src/nexus/bench/hardware_counters.hh) states.
It always yields the baseline — elapsed time plus a reference-cycle count — with no privileges anywhere, including virtualized CI.
A PMU counter the machine cannot read this run comes back with `value_of() == nullopt` rather than erroring, so gate hard assertions on `has_value()`, not on a machine assumption.

### Discovering what a machine can measure

```bash
uv run dev.py profiling counters
```

Prints every counter with `[x]` (measurable right now) or `[ ]`, and — when the CPU has a PMU that this process cannot read — the one-time setup still needed.
`nx::bench::available_hw_counters()` is the same information in code; `nx::bench::print_hw_counters()` is the printer.
`available` means *actually readable now*, not merely "the CPU exposes it": on Windows it is probed by really starting the trace session.

### Platform support

- **Linux** — `perf_event_open(2)`, user space only.
  Gated by `/proc/sys/kernel/perf_event_paranoid`; commonly blocked inside containers/sandboxes.
- **Windows** — a real-time ETW context-switch session (details below).
  Needs a one-time setup to read counters without elevation.
- **macOS / ARM64** — cycles and instructions with no privilege and no setup, from the kernel's per-thread fixed counters (`thread_selfcounts`).
  Both include the thread's kernel time, unlike Linux's user-space-only events, so they differ only for a body that spends time in syscalls.
  The other counters need kperf, which requires root, and are reported unavailable.
  No one-time setup can change that: measured on macOS 26, kperf refuses an unprivileged process even its reads while a root process holds the configuration.

`NX_BENCH_HAS_HW_COUNTERS` (1/0) is a coarse compile-time hint that a real backend was compiled in; the runtime source of truth is always `available_hw_counters()`.

### Windows setup (non-elevated)

Reading PMU counters on Windows goes through an ETW SystemTraceProvider session, which a non-admin can start only after a one-time grant.
Run once, elevated:

```powershell
powershell.exe -ExecutionPolicy Bypass -File tools\setup-pmu-access.ps1
```

It grants these together: Performance Log Users and Performance Monitor Users membership, `SeSystemProfilePrivilege`, and ETW DACLs on the session and System-Trace-Provider GUIDs.
Performance Monitor Users is what lets nexus register the events the HAL lacks (below); without it the data-cache miss counters stay unavailable on AMD, and everything else works.
Sign out and back in afterward (the group and privilege enter the token at logon).
`uv run dev.py doctor` reports whether this is in place.
Without it, `nx::bench` degrades to the baseline and warns once.

### How the Windows backend measures

There is no user-mode API that reads PMU counters directly on Windows, so `nx::bench` gets them out of ETW:

- `TraceQueryInformation(TraceProfileSourceListInfo)` enumerates the CPU's named PMU sources, and the logical counters are mapped onto them **by name**.
  The names differ per CPU and per Windows version, which is expected rather than a problem.
- **A name says little about what a source counts**, so the mapping is calibrated rather than guessed.
  A name that is part of another source's name is matched exactly: `CacheMisses` must not claim `IcacheMisses`.
- **A source can program and run and never count.**
  So once per process, every candidate source runs through a short workload that misses every cache and mispredicts, and one that still reads 0 is not offered.
  The first query or measurement pays for it: 0.23–0.27 s on a Zen 5, two probe sessions of four sources, each session about 75 ms.
  With many devices on the machine a session takes some 0.5 s, as the system writes them all down when it ends.
- **Instructions and cycles alone are never probed**, as no code runs without either: a measurement that asks for nothing else is one session.
  Name them in `hw_measure_config::counters` where that is all a test needs.
- **Several measurements in a row share a session while an `nx::bench::hw_counter_session` lives**, as ending one is nearly all that a measurement takes.
  Each flushes the session instead and waits for its own events, 15 to 50 ms.
  Events of two CPUs are not delivered in their order, so it waits for a switch of a second flush, which comes after all of the first.
  A measurement during which the system dropped events is no reading.
- nexus starts its own private `SystemTraceProvider` session under a fixed GUID, enables `CSWITCH`, and attaches the chosen PMC sources.
  `TracePmcCounterListInfo` picks the counters and `TracePmcEventListInfo` stamps them onto context-switch events.
  Both calls are required: counters attached to no event produce context-switch records carrying no PMC payload at all.
- A background thread runs `ProcessTrace` and tracks the benchmark thread across every scheduling interval.
  It snapshots that CPU's counters on switch-in and adds the delta on switch-out.
  Summing the intervals gives the count for the measured region, so multi-quantum runs and CPU migration both fall out for free.
- A short loop can run entirely inside one quantum, with no context switch at all.
  So the measurement forces a switch just before and just after the body, and bounds counting to that window.

- **Events the HAL lacks are registered for this boot.**
  Before enumerating, nexus registers its raw events for this CPU family as new profile sources.
  The call is `NtSetSystemInformation` with `SystemPerformanceTraceInformation` and `EventTraceProfileSourceAddInformation`.
  That class is undocumented; phnt's `ntexapi.h` names its layout, and the kernel's handler confirms it, on Windows 11 24H2.
  The kernel admits Administrators and Performance Monitor Users, and checks nothing else.
  A registration is not persisted, so the first process after a reboot makes it again; registering a name with the same event again succeeds.

- **A child process is counted over every thread of it**, by `measure_process_hw_counters`.
  The session enables thread events too, whose start and rundown records name each thread's process.
  Each switch-in is snapshot whatever thread it is, and a switch-out folds its interval in where that thread is the process's,
  so a thread's first switch may be delivered before its start record.
  The child starts suspended and runs once its id is known, so none of its threads runs uncounted.

**`ReadThreadProfilingData` is deliberately not used.**
It reads back all zeros in user mode on every machine tried, because its `HwCountersCount` is gated on a global PMC list that cannot be set from user mode.

### What Windows delivers on a Zen 5

Windows' built-in AMD table, `Amd64ProfileSourceDescriptorTable` in the kernel, defines `DcacheMisses` and `CacheMisses` with event 0 and no unit mask: the names are there, an event is not.
So nexus registers three Zen 5 events of its own, from AMD's list as Linux perf carries it (`amdzen5/load-store.json`).

Calibrated on a Ryzen 9 9950X3D2 under Windows 11 against row- and column-major walks of 256 MiB (`wpr -pmcsources` lists the sources):

| source | counts | logical counter |
|---|---|---|
| `TotalIssues`, `InstructionRetired`, `FRRetiredx86Instructions` | retired instructions, all three equal | `instructions_retired` |
| `TotalCycles` | core cycles: 1.3× the reference cycles at boost | `core_cycles` |
| `BranchInstructions`, `BranchMispredictions` | as named | `branch_instructions`, `branch_misses` |
| `DcacheAccesses`, `DCAccess` | L1 data-cache accesses, both equal | `cache_l1d_accesses` |
| `IcacheMisses`, `ICMiss` | instruction-cache misses | none |
| `DcacheMisses`, `CacheMisses` | nothing: 0 through any workload | none |
| `Zen5L1DMisses`: event 0x41, unit 0x07, `ls_mab_alloc` | miss address buffers for demand loads and stores: 224 M column-major, 42 k row-major | `cache_l1d_misses` |
| `Zen5LLCReferences`: event 0x43, unit 0xfe, `ls_dmnd_fills_from_sys` | demand fills from L3 or beyond: 38 M column-major, 18 k row-major | `cache_llc_references` |
| `Zen5LLCMisses`: event 0x43, unit 0x48, `ls_dmnd_fills_from_sys.dram_io_all` | demand fills from DRAM: 248 k column-major, 13 k row-major | `cache_llc_misses` |

**The miss counters count demand fills**, so a line the prefetchers brought in first is not a miss.
The column-major walk misses L1 on nearly every load and still fills little from DRAM on demand: its 8192 live lines fit in L2, and the prefetchers fetch the next ones.

### What Windows registers on a Zen 3

nexus registers three events on a Zen 3 too, from Linux perf's `amdzen3/cache.json`, whose unit masks name fewer sources than Zen 5's:

| source | logical counter |
|---|---|
| `Zen3L1DMisses`: event 0x41, unit 0x03, `ls_mab_alloc` | `cache_l1d_misses` |
| `Zen3LLCReferences`: event 0x43, unit 0x5e, `ls_dmnd_fills_from_sys` | `cache_llc_references` |
| `Zen3LLCMisses`: event 0x43, unit 0x48, `ls_dmnd_fills_from_sys` | `cache_llc_misses` |

Zen 3 and Zen 4 share CPU family 19h and are told apart by model; Zen 4 registers nothing.
**Where a CPU has a registered event for a counter, only that event serves it**, on Zen 3 and Zen 5 alike:
a built-in source of the same name may count something else, so a denied registration leaves the counter unavailable, and the setup hint says so.

### Caveats

- **Limited PMC budget.**
  Only a few hardware counters can be programmed at once: a handful per core, minus whatever already holds one — another ETW session on Windows, the NMI watchdog on Linux.
  The number cannot be queried up front, and it is not the PMU's nominal counter count.
  What an over-wide request costs differs by platform.
  Windows **degrades to as many as fit**, keeping the earliest-requested counters, so put the ones you care about first and a counter that lost the race comes back `nullopt`.
  Linux refuses the whole group when the values are read, so an over-wide pass returns nothing and is indistinguishable from having no PMU access.
  Set `hw_measure_config::measure_all` to lift both: the body is re-run over subsets, halving the width whenever a pass comes back empty, until every requested counter has a value.
  The budget is then never what leaves a counter unmeasured — only this machine being unable to deliver it at all is, which one pass carrying it alone establishes.
  (The body must be deterministic, and runs once per pass.)
- **Windows granularity.**
  Counters are read at context switches, so the measured region is bracketed by forced switches and the count is quantum-granular with a small fixed overhead.
  Good for "what did this whole benchmark cost" and A/B comparisons; not for counting a 200-instruction region.
- **`reference_cycles` is not core cycles.**
  It is an rdtsc/thread-cycle baseline that tracks wall-time, so it does not reflect frequency scaling — but it is always available and enough to show a cost gap.

### Worked example: cache-friendly vs cache-hostile traversal

`libs/base/nexus/tests/bench-cache-traversal-test.cc` walks a 256 MiB `8192 x 8192` array row-major (contiguous inner stride) and column-major (striding a full row per step).
Same work, same instruction stream (vectorization disabled so both retire the same scalar loads) — only the memory access order differs.
A representative run:

| traversal | time | ref_cycles | instructions | llc_misses |
|-----------|------|-----------|--------------|------------|
| row-major | 18 ms | 67M | 537M | 4.2M |
| col-major | 301 ms | 1112M | 539M | 69M |

Near-identical instructions, but the column-major walk pays ~16× the cycles and ~16× the cache misses — the cost the instruction stream hides, made visible.
Run it yourself (it is `nx::config::manual`, so name it exactly):

```bash
uv run dev.py --mirror-test-output test "nexus bench - 2d traversal cache effect"
```

## See also

- [disassembly.md](disassembly.md) — the static side: read the emitted codegen, and with `dev.py assembly trace` see which path an invocation actually ran plus the data it touched.
  That gives a cache footprint the counters here quantify but do not localize.
- [perf-results.md](perf-results.md) — recording benchmark *metrics* over time (`PGO_BENCHMARK` + `nx::pgo`), distinct from the ad-hoc per-region counters here.
- [building-and-testing.md](building-and-testing.md#profiling-a-run) — the other thing "profiling" can mean here: `dev.py --profile` times the *build and test run itself*, not the code it produces.
