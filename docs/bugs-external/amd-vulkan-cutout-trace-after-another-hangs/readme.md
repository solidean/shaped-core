# AMD Vulkan: a ray-tracing pipeline traces black or hangs after some other pipelines traced, from the modules it traces right alone

**Status:** not reduced to a standalone repro; reproduced in shaped-viewer's own test, every run; not yet filed upstream.
Not yet shown to be the driver's rather than ours: what triggers it lives in sv's resource manager, see below.
**Affects:** an AMD Radeon iGPU (RDNA 2), AMD's proprietary Vulkan driver 2.0.353 (2026.04.17) on its older proprietary shader compiler, Windows 11.
The Radeon RX 9070 XT (RDNA 4) on driver 26.11.2, whose compiler is LLPC, traces it right, measured on 2026-12-03.
RADV on the same chip generation traces it right, and so do the Intel Arc B580's Vulkan driver and AMD's own D3D12 driver.
**Found by:** `sv - the path tracer through SGL's binary traces what DXC's traces, on dx12 and on vulkan`, whose cutout case first drew 32 pixels wrong, then nothing.
The SGL-side history is shaped-graphics-language's issue bug-sgl-spirv-cutout-trace-differs-from-dxc-on-amd.

## What happens

The test traces a scene per case through one resource manager, each case through its own ray-tracing pipeline.
The cutout case is a floor, a box and a panel whose per-vertex opacity an any-hit tests stochastically.
Traced alone it agrees with DXC's route to 1e-6 relative.
Traced after certain other cases, it comes back all zeros, and most runs the device is lost a few seconds later:

```
traced first, then cutout                      AMD Vulkan              Arc B580 Vulkan   AMD D3D12
---------------------------------------------  ----------------------  ----------------  ---------
nothing, pbr, openpbr constants, cutout        traces                  traces            traces
unlit, mesh attributes                         black, or device lost   traces            traces
unlit, then pbr, textured, quadrics, openpbr   traces                  traces            traces
```

SGL's SPIR-V and DXC's fail alike, whichever traces first.

## What the reduction found

Measured on 2026-12-03 on the iGPU, by temporary switches in the test, sv's shader generator and sg's vulkan backend, each since reverted.
Every result below repeated on every run.

- **The scenes.** Unlit's floor and its unlit panel, then cutout's panel alone, suffice; the box and the quadrics play no part.
- **The shared manager is the trigger.** The same two cases through a resource manager each pass, whether the first is destroyed or kept alive.
  So a pipeline still alive is not it, and neither is anything the driver keeps between pipelines alone.
- **The pipelines are the same either way.** Every stage's module is byte for byte the same, the pipeline layout comes from one cache, and the descriptor offsets of each dispatch's groups match.
  Only the bindless group's contents and its place in the heap differ: unlit's entries stay ahead of cutout's in a shared manager.
- **The surface ray's any-hit decides it.** Without any-hits, or with that one reduced to `accept`, it traces; the shadow ray's any-hit reduced alone changes nothing.
  It need not read anything: `cutout(c, cutout_seed(p.rng, 1u), 0.5)` fails, while `cutout(c, p.rng, 0.5)` and `cutout(c, 123u, 0.5)` trace.
  So which hits it accepts may matter more than what it reads, since the rays it lets through shade other surfaces.
- **The dispatch writes nothing.** A write of the output as the raygen's first statement never lands.
- **The loss is a hang.** `VK_EXT_device_fault` reports no fault and no address after the device is lost.

Ruled out, each by an experiment:

- the alpha-cutoff box and the quadrics: the floor, a plain box and the panel suffice;
- shaped-graphics' persistent pipeline tier, off under `SC_SG_COLD=pipelines`, and the in-memory `VkPipelineCache` too, passing none;
- the previous case's resources being released and their bindless slots reused, since keeping them alive changes nothing;
- the earlier pipeline being alive, and the second vulkan device of DXC's route, since tracing on SGL's alone fails too;
- a driver cache keyed by entry point, since a name of its own for every module changes nothing;
- an out-of-bounds buffer read, since `robustBufferAccess` and `robustBufferAccess2` change nothing;
- the `StorageBufferArrayNonUniformIndexing` capability neither route declares, patched into every module;
- standard and synchronization validation, which report nothing before the loss.

GPU-assisted validation reports nothing either, and that rules nothing out.
With `VK_KHRONOS_VALIDATION_GPUAV_ENABLE=1` (SDK 1.4.363.1) it was active, forcing the features it needs, and silent on the failing run.
But a planted read of `bindless.buffers` at element 20,000 and up, past its 16,384, in the cutout case traced alone changed 431 pixels and drew no message either.
So GPU-AV does not check indexing through descriptor buffers, which is how sg binds every group.

Reduced further the same day, by temporary edits of the raygen and of sv's generated hit groups:
- the raygen down to one sample: a camera ray, then a bounce loop of trace, add the hit's direct light, step on;
- the closest hit down to filling the payload's fields the raygen reads, plus one shadow ray of its own, which is needed;
- the shadow ray's any-hit down to `accept`, which changes nothing;
- the surface ray's any-hit down to `instance_opacity` and an `accept`.
  Inside it the texture branch and the cutoff read must both be present, though neither runs for this panel, while the constant branch need not.
  The attribute read alone, with or without an untaken texture sample beside it, traces right.
- The two cases' instance records differ only in the cutout panel's `param_offset`: 0 through a manager of its own, 112 through the shared one.
  A constant offset in its place traces right in either, since it changes the compiled code.

So the any-hit's code size matters, which points at the compiler, while a value only the data holds decides it.
The dx12 half, which runs the same manager code, traces the shared sequence right.

Open: whether sv's bindless data is wrong for the rays the any-hit lets through, which dx12 and other drivers would read without a hang, or whether this driver mishandles it.
A standalone pipeline with a light closest hit, then a heavier any-hit, through one device does not reproduce it, so it does not reduce to the pipelines alone.

## Reproducing it

    SC_GPU="Radeon(TM) Graphics" uv run dev.py test "sv - the path tracer through SGL's binary traces what DXC's traces, on dx12 and on vulkan" --thorough --known-issues

`--known-issues` runs it through the skip below; it fails within about 8 s once the shaders are cached.

## What we do about it in the tree

The known issue `amd-vulkan-cutout-trace-after-another-hangs` in shaped-graphics' `known_issues.cc` covers AMD's proprietary Vulkan driver on its older compiler, not LLPC.
`cross-backend-trace-test.cc` skips its vulkan halves by it; the DXIL half still runs on AMD.
No workaround exists, since the cause is not known.

## What to re-check after a driver update

Run the command above; once it passes, the known issue may go.
