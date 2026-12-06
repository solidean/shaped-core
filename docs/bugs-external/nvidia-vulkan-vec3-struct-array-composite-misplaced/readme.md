# NVIDIA vulkan: an array of struct { float3; float } written whole is laid out otherwise than a run-time index reads it

**Status:** open, reproduced standalone on 2026-12-06, not yet filed; worked around in SGL's SPIR-V (EMIT-307).
**Affects:** NVIDIA vulkan driver 621.47, RTX 5070 Ti, Windows 11; seen through shaped-graphics' tests on 617.14 too, on an RTX 5070 laptop GPU.
The same tests passed on 610.88, on an RTX 5080.
**Found by:** `sg vulkan native-spirv backend / ... / sg - an SGL table of structs keeps each field at a run-time index`, then an SGL array of structs read in a table.

## What happens

An array of `struct { float3 a; float b; }` is written whole, by an `OpVariable` initializer or by one `OpStore` of a constant composite.
A load at a run-time index, `table[i].b`, then reads the wrong word: `table[0].b` reads row 1's `a.x`, and `table[1].b` reads 0.
The numbers fit one model: the whole-array write packs `b` into the `float3`'s padding, rows 16 bytes apart,
while the indexed access chain places `b` at byte 16, rows 32 bytes apart.
In SGL's own table of `struct { float3; float; float2; int }` every field read at index 2 lands on another row's field, or past the array as 0.

## The trigger

`table.spvasm` is the whole shader: two rows, written by the variable's initializer, `results[0] = table[params[0]].b`.
`spirv-val --target-env vulkan1.3` accepts every variant below.

| the table | written | index | table[0].b, table[1].b |
|---|---|---|---|
| struct { float3; float }, `Private` | its initializer | run time | **11, 0** |
| struct { float3; float }, `Private` | one `OpStore` of the composite | run time | **11, 0** |
| struct { float3; float }, `Function` | its initializer, or one `OpStore` | run time | **11, 0** |
| struct { float3; float }, `Private` or `Function` | one `OpStore` per row (`rows.spvasm`) | run time | 9, 19 |
| struct { float3; float }, `Private` or `Function` | one `OpStore` per member | run time | 9, 19 |
| struct { float3; float }, any of the above | whole | constant | 9, 19 |
| struct { float4; float } (`float4.spvasm`), struct { float2; float }, struct { float; float } | whole | run time | 9, 19 |

So it takes all three: a `float3` with a scalar after it, the array written whole, and a run-time index.
The storage class is not part of it.

## Why it is not our bug

`repro.cc` is the Vulkan loader and the C++ standard library, and the shaders are hand-written SPIR-V the validator accepts.
SPIR-V gives a `Private` or `Function` variable no explicit layout, so the driver chooses one, and has to choose the same one for writing and reading it.
The controls differ from `table.spvasm` in one thing each and read right.
DXC's SPIR-V of the same SGL table passes because it stores element by element.

## Reproducing it

    uv run run.py [--vulkan-sdk <dir>] [--vendor <hex PCI id>]

It assembles and validates the three shaders with the SDK's `spirv-as` and `spirv-val`, builds `repro.cc` with clang-cl against the SDK's headers and `vulkan-1.lib`, and reads both rows through each.
`--vulkan-sdk` defaults to `$VULKAN_SDK`, then to the newest `~/tools/vulkan-sdk/<version>`; `--vendor 10de` picks the NVIDIA device.
It exits 1 when `table.spvasm` reads wrong while both controls read right, and 0 when all three read right.
On the machine above it prints:

```
device: NVIDIA GeForce RTX 5070 Ti, vendor 10de, driver NVIDIA 621.47
table   table[0].b =   11, table[1].b =    0   WRONG   the table written whole by its initializer
rows    table[0].b =    9, table[1].b =   19   right   control: the same table written a row at a time
float4  table[0].b =    9, table[1].b =   19   right   control: struct { float4; float }, written whole
REPRODUCED: a whole-array write of struct { float3; float } is misread at a run-time index, while row stores and a float4 member read right
```

## What we do about it

sg's vulkan backend reports `feature::float3_table_workaround` on NVIDIA hardware after release 610.88, and nowhere else.
There SGL's SPIR-V writes a table of such rows as `rows.spvasm` does, a store per row, and keeps every other table's initializer: SGL's EMIT-307.
The table test in [compute-struct-arrays-test.cc](../../../libs/graphics/shaped-graphics/tests/compute/compute-struct-arrays-test.cc) holds it on every backend.

dx12 meets no such write: DXIL holds an array of structs as an array per field and lane, as DXC's scalar replacement and SGL's EMIT-293 both write it.
The same table test passes on dx12 through DXC and through SGL's DXIL, on 621.47.

## After an NVIDIA update

Run `uv run run.py`; exit 0 says the driver is fixed.
Then give `float3_table_workaround` an upper release in sg's vulkan backend, so later drivers keep the initializer.
Before filing, check that the installed driver is NVIDIA's newest release, and reproduce there.
