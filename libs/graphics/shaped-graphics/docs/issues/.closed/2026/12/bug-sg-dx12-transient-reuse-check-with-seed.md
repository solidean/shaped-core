---
created: 2026-12-02
tags: [flaky]
refs:
  - file: libs/graphics/shaped-graphics/backends/dx12/tests/dx12-transient-test.cc:80
  - test: sg dx12 - transient buffers and textures asked for in the same order each epoch are made once
closed: 2026-12-02
resolution: fixed
---

# The dx12 placed-pool test counted takes on the context every test shares, and missed one after other tests ran

In the whole `shaped-graphics-dx12-test`, the check `c._placed_pool->taken() - taken_before >= 2 * (epochs - 1)` failed as `9 >= 10` on the hardware backend.
It came with the commit that added the pool and the test, `603a04f6e`.

What settled the cause, measured on 2026-12-02:

- The test alone passed 5 runs of 5; the whole binary failed with every seed tried, also with `--jobs 1`, so it was the order of tests, not tests running beside it.
- It failed the same on an Intel Arc B580 and on an AMD RX 9070 XT (`SC_GPU=9070`), so no driver is involved.
- The test ran on the context the dx12 entry driver shares across the whole run.
  The pool keys a resource by heap, offset and description, so state an earlier test left there can move where an epoch lands, and that epoch makes a resource instead of taking one.
  Which earlier test does it was not pinned down: subsets of the binary by name all passed.
- "no adapter has the LUID ffffffffffffffff" in the same log is not part of it: "sg dx12 - a LUID no adapter has fails creation rather than falling back" logs it on purpose and passes.

The fix, `94885ba1f`: the take count is pinned on the pool itself, in a test of its own, and the epoch test checks only the round trip.
A fix on a context of the test's own, made beside it, passed the whole binary with the seed that failed, 5 runs of 5; the merge kept the one on main.
