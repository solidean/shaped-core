---
created: 2026-12-03
priority: next
refs:
  - file: libs/graphics/shaped-graphics/tests/compute/compute-struct-arrays-test.cc:86
  - test: "*an SGL array of structs keeps each field*"
---

# NVIDIA 621.47's vulkan reads 0 from an SGL array of structs in a table through SGL's own SPIR-V

On an RTX 5080 with driver 621.47, \`sg vulkan native-spirv backend / ... / sg - an SGL array of structs keeps each field, in a variable, in workgroup memory and in a table\` fails deterministically.
\`from_table[0]\` and \`from_table[2]\` read 0, where 57 and 67 are expected (compute-struct-arrays-test.cc:86 and :88).
The variable and workgroup-memory cases pass, and so does the same test on the vulkan backend through DXC's SPIR-V and on dx12.
It passed on driver 610.88 on the same machine, so this is either a driver regression or an SGL SPIR-V layout the new driver reads differently.
Not yet reduced: the next step is to diff SGL's SPIR-V against DXC's for the table read, then a docs/bugs-external repro if the SPIR-V is valid.

## Measured 2026-12-04, RTX 5070 laptop GPU, driver 617.14

- It fails here too, so 617.14 already has it; bug-sg-vulkan-native-spirv-struct-array-table-reads-zero is the same failure.
- SGL's SPIR-V for `split_table` passes `spirv-val --target-env vulkan1.3`.
  The table is one `Private` variable with an `OpConstantComposite` initializer, read by `OpAccessChain` with the loaded index.
  The read at index 0 is right (`pos.x` is 5); both reads at index 2 come back 0.
- DXC's SPIR-V of the same shader, through SGL's HLSL, declares the table as a `Function` variable and stores each element before the reads.
- Dropping the initializer for a store of the whole constant at the entry point's start, still `Private`, fails the same: the initializer is not the trigger.
- Left to try: a `Function` variable, a store per element, and the member indices as `int` as DXC writes them; then a docs/bugs-external repro.
