---
created: 2026-11-29
refs:
  - symbol: imgui_routine::prepare
  - symbol: slug_routine::prepare
  - issue: feat-sg-declare-scope-accesses-up-front
---

# A frame that updates imgui's or slug's atlas still splits the scope once on vulkan

`imgui_routine::prepare` and `slug_routine::prepare` prepare the geometry they upload, so a frame that only draws opens its scope with every barrier behind it.
A frame that also updates an atlas texture, with the list's own copy, still meets that texture's barrier at the first draw sampling it, and vulkan closes and reopens the scope for it.

**Neither prepare knows the target format**, which picks the routine's instance and so the pipeline whose footprint `cmd.raster.prepare_group` reads.
`execute` learns it from the scope, which is too late.

What would close it, roughly:

- `prepare` takes the target format, as `blit_routine::prepare` does, and prepares the atlas groups it will bind; or
- the atlas texture is uploaded through `ctx.upload`, off the list, which the copy queue orders without a barrier in the scope.

How often it costs: once on a frame that adds glyphs or an imgui texture, which is rare after the first frames.
`imgui-routine-test` and the slug examples still allow the warning under this issue.
