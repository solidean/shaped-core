---
created: 2026-12-11
refs:
  - file: libs/base/clean-core/src/clean-core/record/chunk_pool.cc
  - file: libs/base/clean-core/src/clean-core/record/system.cc
---

# A recording kept until exit livelocks every recording thread once its pool is full under backpressure

`rec::config::create_default()` picks `overflow_policy::backpressure` with a 256 MB budget where assertions are on.
Under backpressure, `chunk_pool::acquire` yields in a loop until a chunk comes back to the pool.
A recording that keeps every chunk until the process exits, such as a sampled run written to a `.ccrec` at the end, never gives one back.
So once its 256 MB are used, every thread that records spins in `acquire` forever: the process burns cores and makes no progress.

Seen (measured) in an application recording with stack sampling on, relwithdebinfo-clang on Windows, about 95 s into the run:
a debugger showed the main thread, the `cc-sample` thread and a watchdog thread each in `chunk_pool::acquire` under `writer_rotate`, and nothing returning chunks.
The same run without sampling stays under the budget and finishes.

The compacted recording a run keeps with its logs (`--log-rec`, `NX_LOG_REC_DIR`) hit the same wall in runs of minutes, and no longer does (2026-12-15).
It waited to compact until it held twice its last size, which outgrew the budget; nexus's `run_capture` now compacts at a quarter of the budget at the latest.
What is left is a capture that keeps everything by intent, `--rec` and `--sample`.

Wanted: a full pool never stalls a recorder that has no consumer to wait for.
Options, not decided: backpressure only while a consumer drains chunks, and dropping otherwise (counted in `failed_acquires`);
or the default for a keep-everything recording is `drop` or `grow_unbounded`.
