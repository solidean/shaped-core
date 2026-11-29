---
created: 2026-11-29
refs:
  - symbol: raster_prepare_group
  - file: libs/graphics/shaped-graphics/backends/metal/src/shaped-graphics/backends/metal/metal_command_list.cc
  - issue: feat-sg-declare-scope-accesses-up-front
---

# Preparing a scope on metal applies no binding array declaration

`cmd.raster.prepare_group` applies the raster array declarations alive at that point to the group it prepares on dx12 and vulkan, so the draws find them current.
On metal it declares the group's scalar bindings and its debug window, and no array element: the draws still apply them, and a fragment-stage barrier they need still closes the render encoder.

Metal's `declare_array_accesses` reads the bound groups (`_bound_groups`, one set for every pipeline kind), not a span it is handed as dx12's and vulkan's do.
So it wants the same split those two got: the group loop taking the groups as an argument, which `raster_prepare_group` then calls with the prepared group alone.
An application's skip guard holds only until the next flush, so the prepare flushes after applying, as dx12 and vulkan do.

`sticky-array-test`'s prepared-array test skips on metal under this issue; it needs a Mac to develop and test on.
