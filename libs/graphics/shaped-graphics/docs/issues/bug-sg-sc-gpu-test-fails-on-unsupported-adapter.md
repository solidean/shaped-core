---
created: 2026-12-01
refs:
  - test: "sg dx12 - SC_GPU puts a context on the vendor or the name it gives, and fails where none matches"
  - test: "sg vulkan - SC_GPU puts a context on the vendor or the name it gives, and fails where none matches"
  - file: libs/graphics/shaped-graphics/backends/dx12/tests/dx12-context-test.cc:169-221
  - file: libs/graphics/shaped-graphics/backends/vulkan/tests/vulkan-test.cc:100-130
claimed-by: Claude (for Philip Trettner)
claimed-at: 2026-12-01T09:38Z
---

# SC_GPU tests fail when the selector matches an adapter sg refuses

Both backends' `SC_GPU` test fail on a machine with an Intel Arc B580, an AMD Radeon iGPU (RDNA 2) and an AMD RX 580 2048SP.
Measured on 2026-12-01 with the default preset: one failed check each, `ctx.error().to_string().contains("SC_GPU")`.
It fails the same way at the commit before the BVH builder warm-up, so that change did not cause it.

The test expects every vendor `SC_GPU` names to give either a context or an error that names `SC_GPU`.
A creation that fails for another reason, after the selector matched an adapter, breaks that expectation.

Confirmed: `SC_GPU=amd` matched the RX 580 first, and sg refused it.
On dx12 it reaches shader model 6.7, below sg's 6.8; on vulkan it lacks `VK_EXT_descriptor_buffer`.
The usable Radeon iGPU, next in line, was never tried.

Fixed in both backends' search: a matching adapter below sg's floor is passed over for the next match.
A selector that matches only such adapters fails naming `SC_GPU` and what the first one lacks.
dx12 checks the floor on a device it creates for each candidate, during context creation only, so `has_hardware_adapter` still creates none.
