---
created: 2026-12-27
refs:
  - test: shaped-rendering-test
closed: 2026-12-30
resolution: fixed
---

# shaped-rendering-test hung once 1.3 s into a run, its vulkan and dx12 tests awaited and no thread working

Seen once, on 2026-12-27 on an AMD Radeon RX 9070 XT (driver 32.0.32031.5009), beside shaped-graphics-test and shaped-graphics-dx12-test in a `check` through the build server.
The watchdog ended the run after 90.8 s without a test starting or finishing, seed 2515087709299847119, preset relwithdebinfo-clang.

- The last log line is at 1.323 s, `debug.sgl:2: thread 3`, after both contexts were made.
- `awaiting: "sr vulkan"` and `awaiting: "sr dx12 - hardware"`, no test running and no tracked work outstanding.
- No thread has a scope open but the sampler; the two `async-pool 0` threads and the backends' upload and download threads wait.

The same binary passed all 609 tests in 20 s right after, run alone.

Seen again on 2026-12-30 in shaped-graphics-test, on the same GPU and driver, seed 3010728915899999701.

## Cause

A lock-order deadlock in nexus, since `cd6de393e` gave every scheduled test a slot of `--jobs`; no GPU and no lost wake-up is involved.
A scheduled test took its exclusion tags and then waited for a slot, while a driver holds its slot and its children then wait for their tags.
At `--jobs 2` the two backend drivers held both slots, a scheduled test held `sg-reload-generation` and waited for one, and both drivers' next children waited for that tag.
The second recording fits: 21 of the 22 tests with that tag never began, and the other one ran before the drivers held both slots.
`shaped-graphics-test --jobs 2` with its seed hung again at the first try, and passes all 2655 tests with the fix.

The fix takes the tags after the slot, and queues tests that share a tag ahead of it, so at most one of them holds a slot while it waits.
Pinned by `async invocables - drivers holding every slot of --jobs get a tag that a test waiting for a slot wants too`, which hangs without it.
