---
created: 2026-11-22
priority: next
tags: [half, vulkan, nvidia]
refs:
  - file: libs/graphics/shaped-graphics/tests/differential/corpus/half_math.sgl
  - test: sg differential - every corpus entry point*
  - issue: bug-sg-diff-half-corpus-fails-on-intel
  - issue: bug-sgl-half-conversion-rounds-toward-zero-on-amd
---

# NVIDIA's vulkan elides a float's round trip through a half

On an RTX 4090, driver 610.88, `half_math.sgl`'s `halves` differs from its reference, from the interpreter and from dx12 on the same GPU.
It fails on vulkan's dxc and native routes alike.
`half_math.sgl`'s `known nvidia vulkan` line turns that into an info line naming this issue, and fails once the driver agrees.

## Measured

- 1023 of 1024 elements hold a float's precision where a half's is expected: `0x3efe7280` against `0x3efe8000`, `0x3d4b8ecd` against `0x3d4b8000`.
  These are the values Intel's Arc gives on dx12 (bug-sg-diff-half-corpus-fails-on-intel).
- SGL's SPIR-V writes the round trip as it should: `OpFConvert %half` then `OpFConvert %float`, with no `RelaxedPrecision`.
  DXC's SPIR-V fails the same way, so it is the driver folding the pair, not a route.
- dx12 on the same GPU agrees with the reference, and `half_arithmetic.sgl` passes on vulkan.
- Seen at `6337cd272` on a clean checkout; whether an earlier driver passed is not known.
- An RTX 5080 on the same driver, 610.88, rounds the round trip as it should, on vulkan's dxc and native routes alike (2026-11-23).
  The `known nvidia vulkan` line names the vendor alone, so the differential tests fail there for agreeing.

## Open

- Whether the `RoundingModeRTE` execution mode for 16-bit floats keeps the driver from folding; on RADV it does not.
- Whether NVIDIA's vulkan keeps a `NoContraction` `OpFConvert` and a pack and unpack, as Mesa does, so `float_round_trip_workaround` could hold there too (EMIT-282).
- Since EVAL-96 lets `.fast` and `.specials` keep a half at a float's precision, the fold fails only the precise twin and the GPU-to-GPU tests, which the file's `precise` and `across` lines log.

Measured on 2026-11-30 on an NVIDIA GeForce RTX 5070 Laptop GPU, Vulkan driver 617.14:
`half_math.sgl` agrees with its reference and with the interpreter, through dxc and native alike, so the `known` line fails the differential tests there.
Run seed 3678865342884912069 on relwithdebinfo-clang.
Whether a driver update fixed it everywhere, or this GPU never showed it, is open.

Bounded on 2026-12-06 as `known nvidia<=610.88 vulkan`, the newest release seen diverging, so a later driver is held as if the line were absent.
On releases up to it the line logs whether they diverge or not.
Every GPU seen agreeing is a Blackwell, the RTX 5080 already on 610.88, and the one seen diverging an Ada, so the fix may be the architecture rather than the driver.
An RTX 4090 on a release after 610.88 is the measurement that would tell, and it fails there if it still diverges.

**It is the architecture and not the driver**, measured on 2027-01-01: an RTX 3080 Ti Laptop GPU, an Ampere, diverges on 617.14 by dxc and native alike, 1023 of 1024 elements.
That is the release on which the RTX 5070 Laptop GPU agrees.
So the lines are without a bound again, and a GPU that agrees is told in the log.
What is known fails no test (Philip, 2027-01-01): it blocked ships that had nothing to do with it.
