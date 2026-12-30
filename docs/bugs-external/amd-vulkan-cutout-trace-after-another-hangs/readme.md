# AMD Vulkan: an any-hit runs the reads of a branch it does not take, so their bytes change the image

**Status:** reproduced standalone, reported to AMD; worked around in shaped-viewer's cutout reader.
**Filed:** with AMD on 2026-12-04 through the AMD Bug Report Tool 1.7 (Adrenalin 26.11.2), which returns no ticket number or link.
The report carries a standalone package of `repro.cc`, the three variants' directories built as `run.py` builds them, and a `cl` build script, with no Python; a reply comes by email, if any.
Its modules are these with their debug names stripped and the entry points renamed; they reproduce the same.
**Affects:** an AMD Radeon iGPU (RDNA 2), AMD's proprietary Vulkan driver 2.0.353 (2026.04.17) on its older proprietary shader compiler, Windows 11.
Reproduced again on 2026-12-04 on the same iGPU under Adrenalin 26.11.2, whose vulkan driver still reports 2.0.353: the block at 112 drew a mean of 0.159 to 0.161.
The Radeon RX 9070 XT (RDNA 4) on driver 26.11.2, whose compiler is LLPC, and the Intel Arc B580 replay it right.
RADV on the same chip generation traced the original right, and so does AMD's own D3D12 driver.
**Found by:** `sv - the path tracer through SGL's binary traces what DXC's traces, on dx12 and on vulkan`, whose cutout case traced black, or lost the device, after an earlier case.
The SGL-side history is shaped-graphics-language's issue bug-sgl-spirv-cutout-trace-differs-from-dxc-on-amd.

## What happens

shaped-viewer's cutout any-hit reads a triangle's opacity through its instance record, in one of three ways, by the record's `opacity_kind`.
The panel's is an attribute; the texture way, which reads a UV descriptor at `param_offset + opacity_uv_offset`, is not taken.
For the panel `opacity_uv_offset` is the "none" sentinel `0xFFFFFFFF`, so that untaken read would land on the 4 bytes below the parameter block.

The replay below is one dispatch of the viewer's path tracer: its own six modules, its bindings, and the bytes its buffers held.
The panel's parameter block is moved, and nothing the taken ways read changes:

```
the panel's parameter block                    RDNA 2 iGPU (older compiler)    RX 9070 XT (LLPC)    Arc B580
---------------------------------------------  ------------------------------  -------------------  --------
at 0                                           0.233224                        0.233224             0.233224
at 112, another block's 0.9s below it          wrong: 0.146 to 0.154           0.233224             0.233224
at 112, those 16 bytes zeroed                  0.233224                        0.233224             0.233224
```

The numbers are the image's mean; the wrong one varies from run to run.
At 112 the untaken read meets `0.9f`, whose bits as a descriptor index are 1061997773, far past the 16384 elements of `bindless.buffers`.
Moving the block across offsets 16 to 160 gives a wrong image wherever the bytes below hold such a value, and a right one where they are zero.
Pointing `opacity_uv_offset` at an all-zero region instead of the sentinel also gives the right image, which pins the read to that branch.

In the viewer the same dispatch loses its writes or the device: an earlier scene in the same resource manager leaves its blocks below the cutout panel's.
A manager of its own puts the panel's block at 0, where the untaken read falls far out of range, and the dispatch traces right.

## Why it is not our bug

`repro.cc` is Vulkan's headers and loader and the C++ standard library; the modules are SGL's, dumped as shaped-graphics handed them to the driver.
In `any_hit.spvasm` the texture way, block `%648`, is the false target of `OpBranchConditional %169 %644 %648`, and `%169` is `opacity_kind == 2`, true for the panel.
Its reads sit inside that block, so a driver may not run them; the result depends on the bytes they read, so this one does.
The same modules and data replay right on two other drivers.

A smaller port of the any-hit, in the same shape and with the same bytes below the block, replays right on the iGPU too.
So which reads the compiler runs ahead depends on more of the module than was pinned down; the dumped modules are the repro.

## The files

| file | what it is |
|---|---|
| `repro.cc` | the replay: rebuilds the dispatch's set layouts, buffers, scene and one ray-tracing pipeline, bound through one descriptor buffer as shaped-graphics binds it, and prints the image's mean |
| `run.py` | builds the replay and runs the three variants on every vulkan device |
| `modules/p1_s0..5.spv` | the raygen, the two misses, the closest hit, the surface any-hit and the shadow any-hit |
| `any_hit.spvasm` | the surface any-hit's disassembly |
| `layout.txt` | every binding the modules declare: set, binding, type, count, name |
| `data/` | the frame constants, background and instance record the dispatch read, the first 4 KiB of the four bindless pools, and the instance's geometry |

The modules come from the viewer's test reduced for this hunt: a raygen of one sample's bounce loop, a closest hit that fills the payload and traces one shadow ray, the shadow any-hit `accept`.
The surface any-hit is the viewer's own cutout reader.

## Reproducing it

    uv run run.py [--vulkan-sdk <dir>]

It needs the Vulkan SDK for the headers and the loader, found through `--vulkan-sdk`, `$VULKAN_SDK` or `~/tools/vulkan-sdk/<version>`.
It exits 1 when an AMD device draws the block at 112 differently from the other two variants, 0 when every device draws them alike, and 2 when the run is inconclusive.
`repro.exe <dispatch dir> --device <substring>` replays one directory laid out as `run.py` lays its variants out.

## What we do about it in the tree

shaped-viewer's `instance_opacity` (shaders/sgl/tracer_shade.sgl) clamps the two indices its texture way reads from memory to their arrays.
Then a read the driver runs ahead meets a real descriptor whatever the bytes hold; it names this directory.
With it the original test traces every case right on the iGPU, the native routes against DXC's.

The known issue `amd-vulkan-cutout-trace-after-another-hangs` stays, for what the clamp does not cover.
`sv vulkan - the path tracer traces what it traces on dx12, to rounding` still finds the iGPU's vulkan cutout differing from its dx12 in about 170 pixels, by up to 0.12, without a hang.
That difference predates the black images, and whether it is the same defect through another reader is not known.

## What to re-check after a driver update

Run `uv run run.py`; once it exits 0, the clamp may go.
Run `uv run dev.py test "sv vulkan - the path tracer traces what it traces on dx12, to rounding" --thorough --known-issues` on the iGPU; once it passes, the known issue may go too.

## Draft upstream report

The report filed with AMD on 2026-12-04 grew from this draft, with the three variants' results inline.

**Title:** Vulkan (RDNA 2, older shader compiler): an any-hit shader executes buffer reads of an untaken branch, and indexes a descriptor array with what they return

**Environment:** AMD Radeon integrated graphics (RDNA 2), Adrenalin 2026.04.17 (vulkan 2.0.353, the proprietary compiler, not LLPC), Windows 11, VK_EXT_descriptor_buffer.

**Summary:**
An any-hit shader branches on a value read from a storage buffer; the taken branch is correct, and the untaken one reads a descriptor index from memory and indexes a `StorageBuffer` array with it.
The image depends on the bytes that untaken branch would read: with an out-of-range index there it is wrong (and in the original application the device is lost), with zeros there it is right.
The SPIR-V keeps those reads inside the untaken block; an RX 9070 XT on LLPC and an Intel Arc B580 replay the same modules and data right.

**Steps:** `uv run run.py`, or `repro.exe <dir>` on the three directories it builds.

**Expected:** the same mean, 0.233224, for all three variants.

**Actual:** 0.146 to 0.154 for the block at 112 with nonzero bytes below it.

**Attachments:** this directory; `any_hit.spvasm` is the shader whose untaken block `%648` decides the result.
