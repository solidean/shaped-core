---
created: 2026-12-05
tags: [raster]
---

# sg has no store ops: a pass cannot discard a target at its end

A rendering scope says how each target begins (`cleared`, `preserved`, `discarded`), never how it ends, so every target is stored.
A depth buffer no later pass reads is still written back to memory.

- **Where it pays**: tile GPUs, Apple silicon and mobile, which is metal and shaped-xr's Quest path; on desktop dx12 and vulkan the store is nearly free.
- **Natively**: vulkan `VK_ATTACHMENT_STORE_OP_DONT_CARE` / `NONE`, dx12's render-pass `D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_DISCARD`, metal `MTLStoreActionDontCare`, webgpu `storeOp: "discard"`.
- **Likely shape**: an end beside each target's begin in `rendering_info`, stored by default.
  A discarded target's contents are undefined afterwards, so sg's access tracking must treat it as written with nothing a later read may rely on.

Surfaced by the Vulkan migration guide (libs/graphics/shaped-graphics/docs/migrate-from-vulkan.md).
