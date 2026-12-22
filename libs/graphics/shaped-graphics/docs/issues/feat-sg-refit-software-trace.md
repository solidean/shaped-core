---
created: 2026-12-08
priority: someday
parent: epic-sg-acceleration-structure-gaps
refs:
  - symbol: sg::accel_build_flag::software_trace
---

# Refit a BLAS built with software_trace

refit_blas asserts on a BLAS built with software_trace, since its software structure is written on the CPU at build time, into a pool region nothing may change.
A refit would write a new region from the cpu_* spans and swap the BLAS's region, which a TLAS built after it would read, thread-safely against concurrent TLAS builds.
Decision D2 of docs/plans/blas-refit.plan.md left it out.
