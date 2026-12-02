---
created: 2026-12-01
refs:
  - file: libs/base/clean-core/src/clean-core/platform/stack_capture.cc
  - test: shaped-xr-test
---

# The stack sampler's thread can fault unwinding a suspended thread, crashing the process

Seen once, in `shaped-xr-test` under the full `dev.py check` test run on Windows, relwithdebinfo-clang, an Intel Arc B580:
an access violation on the sampler's own thread, in `cc::unwind_snapshot::create` (stack_capture.cc:826), called from the sampling lambda (sampling.cc:873).
The test awaited was "shaped-xr session - a hand is drawn where its pose puts it, on dx12", with Monado's simulated HMD and its Vulkan compositor threads running.

Run alone, the binary passes, five times in a row.
Hypothesis, not proven: the sampler suspends a thread of the runtime's, Monado's or a driver's, whose stack the unwinder cannot walk, and reads past what it may.
A sampler walking a foreign thread should give up on that sample rather than fault the process.
