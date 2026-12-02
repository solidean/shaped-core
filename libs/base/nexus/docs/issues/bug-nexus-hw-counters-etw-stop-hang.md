---
created: 2026-12-02
tags: [bench, windows, flaky]
refs:
  - symbol: nx::bench::measure_hw_counters
  - file: libs/base/nexus/src/nexus/bench/impl/hardware_counters_windows.cc
---

# measure_hw_counters hung at the end of a measurement on Windows, waiting for its ETW consumer thread

A consumer's manual test read instructions retired with `nx::bench::measure_hw_counters`, 8 passes around one body, for 4 configurations in a row.
It hung in 2 of 8 runs on 2026-12-02, and the nexus watchdog ended the process after about 35 s without test progress.
Each time the earlier passes had returned their readings, so the hang was in one measurement's teardown, not at the first one.

Where the stacks stood, from the watchdog's crash report (measured):

- the test thread in `run_with_sources` (`hardware_counters_windows.cc:558`), in `WaitForSingleObject(consumer_thread, INFINITE)`, after `ControlTraceA(..., EVENT_TRACE_CONTROL_STOP)`;
- the consumer thread in `consumer_proc` (`hardware_counters_windows.cc:449`), still inside `ProcessTrace`, which returns once the session is stopped and its buffers drained.

So the stop was issued and `ProcessTrace` never returned.
Hypothesis, unconfirmed: the stop failed or was lost, its result is not checked, and the infinite wait has nothing to end it.
The machine was 85 - 95 % busy, where the profiling guide already notes that the real-time session drops events.

Setup: Windows 11, AMD Ryzen 9950X3D2, shipping preset (clang, release), PMU access granted, the body single-threaded under a `cc::singlethreaded_scheduler`; each pass took about 0.3 s.
The 6 runs that completed read clean, the passes of one configuration within 0.1 % of each other.

What would settle it: `ControlTraceA`'s status on the stop, and a bounded wait for the consumer that reports, and gives up the reading, when the trace does not end.
