---
created: 2026-12-15
refs:
  - file: extern/shaped-core/libs/base/clean-core/tests/memory/default_memory_usage-test.cc
---

# 'the live bytes count a block' fails now and then in a full run: near(during, block) past its 8 MB of noise

"allocation - the live bytes count a block from when it is handed out until it is taken back" failed once in a full run of clean-core-test:
`CHECK(during >= block)` held, `CHECK(near(during, block))` did not, so the live bytes grew by more than the block and its 8 MB of noise while the block was held.
Three full runs after it passed, and so do runs of it alone; the test is `exclusive()`, so what else allocated is not another test's body.
The sibling "a thread still running counts toward the live bytes" was flaky the same way and now runs an attempt again until both steps hold
(bug-allocation-live-bytes-test-flaky, closed 2026-11-29); this one has no such retry.
Seen on 2026-12-15 in symbolic-compile-engine's build of clean-core-test linked from its own code generation, Windows x64, no run seed kept.
