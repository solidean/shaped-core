---
created: 2026-12-04
priority: next
refs:
  - file: libs/base/clean-core/src/clean-core/record/sampling.cc
  - test: "record/sampling - a sampler writing into a pool under backpressure*"
closed: 2026-12-04
resolution: fixed
---

# The sampler wrote record.thread_run under the thread registry lock and deadlocked with the drain under backpressure

The sampler wrote each tick's `record.thread_run` inside `with_nth_thread_state`'s callback, with the registry lock held.
Under `overflow_policy::backpressure` that write waits in `chunk_pool::acquire` once the pool is dry.
Only the drain recycles chunks, and `drain_all` takes the same registry lock first, so neither moved again.
Seen as a consumer's test binary hanging with no test running, every writer in `chunk_pool::acquire`, under load about one run in two.

The fix reads the run inside the callback and writes it after the lock is released.
`record/sampling - a sampler writing into a pool under backpressure never waits for a chunk while holding the thread registry` hung on its first run without it, and passed 20 of 20 with it.
