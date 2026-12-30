---
created: 2026-12-21
refs:
  - file: libs/base/nexus/src/nexus/bench/impl/hardware_counters_linux.cc
---

# measure_process_hw_counters counts another process on Linux and macOS too

`nx::bench::measure_process_hw_counters` counts a child process's whole run on Windows, through the ETW session the
thread counters use; on Linux and macOS it returns an error.

- **Linux**: `perf_event_open` on the child's pid with `inherit` set counts it and every thread it starts,
  the child started stopped until its counters are opened.
- **macOS**: kperf needs root for another process, so likely only `rusage`-style cycles, or nothing.
