---
created: 2026-12-08
priority: normal
parent: epic-sg-acceleration-structure-gaps
refs:
  - file: libs/graphics/shaped-graphics/src/shaped-graphics/command_list/raytracing.cc
---

# Order a refit against traces of a partitioned tlas

A tlas records the BLASes built with allow_update that it places, which its traces declare accel_read on and the stale check compares refit counts against.
A partitioned tlas records none, so a refit of a BLAS one of its slots names is not ordered after earlier traces of it, and a trace after the refit is not refused.
It would record them per update, the slots written and updated, as it holds the BLASes.
