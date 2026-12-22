---
created: 2026-11-30
refs:
  - file: libs/graphics/shaped-graphics/tests/compute/compute-struct-arrays-test.cc
  - test: "sg - an SGL array of structs keeps each field, in a variable, in workgroup memory and in a table"
closed: 2026-12-06
resolution: duplicate
---

# An SGL array of structs read from a table comes back zero on Vulkan's native SPIR-V

On the vulkan-native-spirv backend, the test's read of the struct array from a table returns 0 where it expects 57 and 67 (`from_table[0]` and `from_table[2]`).
Measured on 2026-11-30: NVIDIA GeForce RTX 5070 Laptop GPU, Vulkan driver 617.14, relwithdebinfo-clang, run seed 3678865342884912069.
Reproduce with `uv run dev.py test shaped-graphics-test --seed 3678865342884912069`.
The variable and workgroup-memory cases of the same test pass, and so do dx12 and Vulkan through dxc; only the table read through native SPIR-V fails.
Recent SGL work on struct arrays (18ba07957, DXIL's split of an array of structs) is the nearest change; untested whether it is the cause.
