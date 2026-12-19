---
created: 2026-12-19
claimed-by: Philip Trettner
claimed-at: 2026-12-19T20:18Z
---

# A sticky node homed on a pool runs every segment on the one worker it was bound to, which nobody names

A frame that keeps thread-bound state across its segments needs every segment on one thread.
The case that asks for it: a parser that runs on a fiber of its own and suspends where it waits, in a project built on shaped-core.
Resumed on another worker it breaks, as a compiler computes a thread-local's address once in a function and keeps it across calls,
clean-core's own per-thread node allocator included; clang-cl ignores MSVC's `/GT`, which would stop that.

Wanted: `async_home_options{.sticky = true}`.
- A node homed on a pool with it is bound, as it is made, to one of the pool's workers, round-robin, and runs every segment on that thread.
- Nobody names the worker: the pool keeps a home for each, which only that worker takes from, never a thief or a participating foreign thread.
- A wake routes it there as any home's does; a home running everything on one thread is sticky already.

## Done, 2026-12-19

`async_home_options::sticky`, a fourth bit of the home word: `async_make_home_word` binds a sticky node through `async_scheduler::bind_sticky`.
A pool answers with the home it keeps for one worker, in turn, whose queue only that worker takes from;
`async_scheduler::runs_here` lets that worker run what is homed there though the pool is the scheduler current on it.
A push to a worker's queue wakes every sleeper, as they share one condition variable: the others sleep again.
async-sticky-test pins the binding, a frame waking from a foreign thread resuming on its worker every time, and a participant never running one.
