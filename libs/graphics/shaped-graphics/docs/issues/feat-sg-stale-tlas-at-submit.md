---
created: 2026-12-08
priority: someday
parent: epic-sg-acceleration-structure-gaps
refs:
  - file: libs/graphics/shaped-graphics/src/shaped-graphics/raytracing/acceleration_structure.cc
---

# Check a stale TLAS at submit, across lists

A trace asserts when a BLAS under its TLAS was refit after the TLAS was built, comparing refit counts as the trace is recorded.
A refit recorded in a list submitted after the trace's list is not caught then, and one recorded before a trace that is submitted first is flagged though the trace ran first.
Comparing at submit would be exact across lists.
Decision D5 of docs/plans/blas-refit.plan.md chose the record-time check.
