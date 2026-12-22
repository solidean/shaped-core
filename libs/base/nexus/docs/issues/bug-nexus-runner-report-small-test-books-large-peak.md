---
created: 2026-12-02
refs:
  - file: libs/base/nexus/tests/test-runner-report-test.cc
  - test: "runner report - each test has its wall-clock interval, and a test's large blocks are booked to it"
---

# runner report: a small test is sometimes booked a large_peak_bytes, so its check fails under a full parallel run

The check `!small.has("large_peak_bytes")` failed once, in a full `dev.py ship` gate on Windows, preset `relwithdebinfo-clang`.
The rerun of that one test passed, so the build server reported it as a flake.

Measured: one failure, in a run where 25 test binaries ran side by side through the build server.
Run seed 8005013496839215485, which reproduces the order: `uv run dev.py test nexus-test --seed 8005013496839215485`.
Not yet tried: whether that seed alone reproduces it.

Hypothesis, unverified: a large block allocated on another thread, or by another test of the same binary, is booked to the small test's interval.
