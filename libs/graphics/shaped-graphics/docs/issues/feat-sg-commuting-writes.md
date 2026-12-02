---
created: 2026-12-01
priority: someday
refs:
  - file: libs/graphics/shaped-graphics/docs/concepts/barriers.md
---

# Writes declared as commuting skip the hazard barrier between consecutive dispatches

sg barriers every unordered write against the write before it on the same resource ([barriers.md](../concepts/barriers.md)),
since it cannot know whether the two may overlap.
A common GPU-driven pattern makes that barrier needless and costly:
many small dispatches each append to one buffer, taking a slot with an atomic add and writing only that slot.
Atomic adds commute, the slots are disjoint, and none of the dispatches reads what another wrote,
so they may run overlapped; sg serializes them instead, and with thousands of dispatches the GPU idles between each.
Batching them into fewer dispatches is the better fix where it can be done, and this is for where it cannot, or not yet.

## Wanted

- **A write declared per access as commuting**: atomic accumulation, appends through an atomic counter, or writes to slots no other access of the group touches.
- **No barrier between consecutive accesses that both declare it on the same resource.**
  Any other access, a read or a plain write, still waits on all of them, so everything outside the group keeps its guarantee.
- dx12 and vulkan leave the barrier out; webgpu, which orders its own passes, ignores the declaration.
- **A switch that ignores every declaration**, by environment or the debug layer, so a race a wrong one hides shows as a difference between two runs.

## Open

- The spelling: a flag on the binding's read-write view, or an access kind of its own.
- Whether the validation layer can catch a declared write that reads what another wrote.
