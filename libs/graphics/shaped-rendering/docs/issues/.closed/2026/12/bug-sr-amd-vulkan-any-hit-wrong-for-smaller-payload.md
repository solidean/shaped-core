---
created: 2026-12-03
refs:
  - test: "sr::slug traced - a pipeline's hit group cuts the same rays with slug.decide as its any-hit"
  - file: libs/graphics/shaped-rendering/tests/shaders/slug_traced_pipeline.sgl
closed: 2026-12-03
resolution: fixed
---

# On AMD's vulkan driver, a pipeline any-hit of SGL's SPIR-V ignores hits it accepts, for the ray type whose payload is smaller

Measured on 2026-12-03, AMD Radeon RX 9070 XT, vulkan driver 26.11.2 (LLPC), `relwithdebinfo-clang`.
The test's pipeline traces each pixel twice through one hit group whose any-hit for both ray types is `slug.decide`.
On `sr vulkan - native-spirv` alone, 30 pixels of one row (y 31, x 8 to 37) come back unblocked though the point test puts them inside the rectangle.
They are not edge pixels: the row lies 0.9 px inside the rectangle's top edge, and x 38 to 47 of the same row pass.
dx12 on both routes, vulkan through DXC's SPIR-V, and Intel's B580 on every route pass.

What decides it, each by editing the test's shader and rerunning:
- the ray type whose payload is smaller than the pipeline's largest fails, and only it;
- an occlusion payload of 1 or 2 fields fails the occlusion ray, 3 fields (the surface payload's shape) passes, and 4 fields moves the failure to the surface ray;
- `bool` against `int` in the payload, the trace flags, and the order of the two traces change nothing.

The two any-hit modules are identical but for the payload type, and both pass `spirv-val --target-env vulkan1.3`.
DXC's SPIR-V of the same any-hit passes on the same driver; it declares only the builtins it loads, where SGL's declares eleven and loads two.
Hypothesis, unconfirmed: AMD's compiler mishandles an any-hit whose payload is smaller than the pipeline's maximum, in some shape SGL's module has and DXC's lacks.
sv's shadow payload (8 bytes) is smaller than its surface payload, so sv's vulkan tracer may meet it too.

Next: docs/bugs-external's procedure, a standalone pipeline with two ray types of unequal payloads; then strip the unused builtins from SGL's module to see whether they are the trigger.

## Log

**2026-12-03: reproduced standalone, and the 30 pixels were the check cap.**
Every occlusion ray of the test missed on SGL's SPIR-V, 3328 of 3328 hit pixels; nexus stops a test after 30 failed checks, which showed as one row.
Reduced: an any-hit that never touches its payload loses the hits it accepts on LLPC, where another of the pipeline's payloads is larger, and the ray's miss runs.
The slug decision, the unused built-ins and the surface ray's own stages play no part; loading and storing the payload back, as DXC's any-hit does, runs right.
docs/bugs-external/amd-vulkan-any-hit-untouched-small-payload-ignores-hit reproduces it, and EMIT-304 is the workaround in SGL's SPIR-V writer.
The test passes on the RX 9070 XT with it.
