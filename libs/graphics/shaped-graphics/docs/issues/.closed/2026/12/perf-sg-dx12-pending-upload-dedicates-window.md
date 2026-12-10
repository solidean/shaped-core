---
created: 2026-12-10
refs:
  - file: libs/graphics/shaped-graphics/backends/dx12/src/shaped-graphics/backends/dx12/dx12_upload_async.cc
closed: 2026-12-10
resolution: fixed
---

# sg dx12: every async upload whose destination a pending list used takes a copy window to itself

An async upload's wait token is the last direct-queue list that used its destination, a whole resource.
While that list is still running, the job is risky: it may not join a window that finished an upload, and once in one, no other job may join it (`candidate_for`).
So a burst of uploads into buffers every frame uses, shared geometry pages above all, packs one job a window.

- **Measured**: a burst of thousands of mesh and texture uploads at an application's start froze its frames for about 2 s.
  The copy actor reuses three staging windows, so it waits on the GPU for the window three back;
  the GPU's frame lists wait on those same uploads' completion values, so both crawl a job at a time.
- **The rule is stricter than the deadlock it prevents**: a window's wait on list `t` deadlocks only if `t` waits on a value the window finishes.
  A list waits only on values reserved before it was submitted.
  So a job reserved after list `t` was submitted may share a window waiting on `t`.
- **Wanted**: each job records the last list submitted when its value was reserved, under the reservation lock its token is taken under,
  and jobs share a window while every one of them was reserved after the highest token the window waits on.
  A burst reserved in one frame then fills whole windows again.
- Held by a test that queues many uploads into a resource a pending list used, and counts the windows they take.

## Fixed

- **The rule**: each job records `reserved_after`, and a window waits on a pending token no higher than the lowest `reserved_after` it holds;
  a job owing a readback keeps the strict rules.
  Held by "uploads into a buffer a pending list used share a copy window and land after it", which stalls at 4 of 17 jobs under the old rule.
- **A second cause, found measuring the fix**: a pick's scan stopped early in an async window alone, and a window is streaming-primary
  whenever streaming is owed bandwidth, with no streaming job active or not; with none active, the pick is the first eligible async head again.
- An application's start of thousands of texture-level uploads, a 2 s freeze before, froze its frames for 0.3 s at most after both.
