---
created: 2026-12-05
tags: [query]
---

# sg has no occlusion or pipeline-statistics queries

Timestamps are sg's only query.
D3D12 and Vulkan users reach for two more:

- **Occlusion**: `D3D12_QUERY_TYPE_OCCLUSION` / `BINARY_OCCLUSION`, `VK_QUERY_TYPE_OCCLUSION`, metal's visibility result buffer, webgpu's `occlusion` query set.
  Culling mostly happens in compute now, so this is for conditional rendering and the odd visibility test.
- **Pipeline statistics**: invocation and primitive counts, for profiling.
  dx12 and vulkan have them; metal and webgpu have no equivalent, so they are a capability a context reports.

Nothing in the repository needs either yet.
The readback would follow timestamps: resolved at the epoch's end and handed back as a future.
