---
created: 2026-12-27
refs:
  - test: shaped-rendering-test
---

# shaped-rendering-test hung once 1.3 s into a run, its vulkan and dx12 tests awaited and no thread working

What is wrong or wanted, and what is already known.
Seen once, on 2026-12-27 on an AMD Radeon RX 9070 XT (driver 32.0.32031.5009), beside shaped-graphics-test and shaped-graphics-dx12-test in a `check` through the build server.
The watchdog ended the run after 90.8 s without a test starting or finishing, seed 2515087709299847119, preset relwithdebinfo-clang.

- The last log line is at 1.323 s, `debug.sgl:2: thread 3`, after both contexts were made.
- `awaiting: "sr vulkan"` and `awaiting: "sr dx12 - hardware"`, no test running and no tracked work outstanding.
- No thread has a scope open but the sampler; the two `async-pool 0` threads and the backends' upload and download threads wait.

The same binary passed all 609 tests in 20 s right after, run alone.
Hypothesis: a wake-up lost between a GPU completion and the async node awaiting it, under load.
