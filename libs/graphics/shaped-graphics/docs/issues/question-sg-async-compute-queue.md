---
created: 2026-12-05
priority: someday
tags: [queue]
---

# Should sg expose an async compute queue?

sg exposes one direct queue plus the copy queue its transfer systems drive.
D3D12 and Vulkan users expect a compute queue that overlaps graphics work.

- **Measured**: recent experiments with async compute did not pay off.
- **Known hard part**: it interacts badly with epochs, since a cross-queue dependency is a synchronization sg would have to infer the way it infers barriers.
- **Status**: someday; this issue exists so the question is tracked, not because work is planned.

What would reopen it: a workload where a profile shows graphics leaving the GPU idle that compute could fill.
