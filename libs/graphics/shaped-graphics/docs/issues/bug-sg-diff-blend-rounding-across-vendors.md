---
created: 2026-12-08
priority: normal
refs:
  - test: sg differential - every corpus entry point computes alike on every backend and route of this machine
---

# blend_equations' over blend differs by one step of rgba8 between NVIDIA on vulkan and Intel on dx12

On a machine with an RTX 5080 (vulkan, driver 621.47) and an Arc B580 (dx12, driver 32.0.101.9175), the differential test fails on blend_equations.sgl blended_ps.
6 of 1024 elements of the over blend differ beyond relative 0.005, each by one step of 8 bits: 0.5019608 against 0.49411765.
Both of vulkan's routes, DXC and native, differ from dx12's DXC route alike, so it is the blend unit's rounding into the 8-bit target, not a compiler's.
The tolerance or the inputs want to allow one step of the target's format, or keep away from a rounding tie.
