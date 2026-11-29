---
created: 2026-11-29
refs:
  - test: allocation - a thread still running counts toward the live bytes once it publishes its counts
  - file: libs/base/clean-core/tests/memory/default_memory_usage-test.cc:66-108
closed: 2026-11-29
resolution: fixed
---

# clean-core's 'a thread still running counts toward the live bytes' fails in a full run, all three checks, and passes alone

Seen 2026-11-29 in a consumer's `ship`, gating shaped-core with `check test`: clean-core-test failed this one test, run seed 7628374978322604177.
All three of its checks failed (lines 99, 102 and 105), so the process-wide live bytes moved by far more than noise while it ran:
line 102 asks for a growth of at least the 64 MiB the thread allocated and published, and did not see it.
A crash-report test in the same binary had just written a report and a minidump, and the runner's cc-sample and cc-record threads were live.
Run alone right after, with `--repeat 20`, it passed every time.

Hypothesis, not measured: `exclusive()` keeps other tests out, but not the runner's own threads or a neighbor's leftover work, and those allocate and publish into the same process-wide count.

## Fixed

The failed run's XML had the published offset at 15729536 against the 67108864 the thread published, and all three steps off alike:
some 51 MB of another thread's frees landed after `before` and before the first step, a constant offset over the whole attempt.
That is the contract (allocation.hh: the live bytes are exact only once every thread has published), so the test retries instead of narrowing a window.
It runs the attempt up to 5 times, each on a fresh thread, and checks the first in which all three steps hold, with every attempt's offsets dumped on failure.
A broken publish fails every attempt.
Checked: the allocation tests pass, and the whole clean-core-test passed 10 runs in a row; the flake was rare, so that is no proof on its own.
