---
created: 2026-11-14
refs:
  - test: "sv agreement - every denoiser keeps the image's brightness and brings it closer to the converged one"
  - test: "sv agreement - the comparison tells the Cornell box's direct light from its full transport"
  - file: libs/graphics/shaped-graphics/src/shaped-graphics/context/pipeline_cache.cc
  - issue: perf-sg-raster-pipelines-never-persist
  - file: libs/graphics/shaped-graphics/backends/dx12/src/shaped-graphics/backends/dx12/dx12_runtime.cc
  - file: libs/graphics/shaped-viewer/tests/raster-bound-test.cc
---

# The GPU faults while a second direct queue shares the hardware tests' dx12 device

Seen on an RTX 4090 (2026-11-14) and an RX 9070 XT with driver 32.0.32029.2010 (2026-12-09); measured on the latter.
The device is removed with DXGI_ERROR_DEVICE_HUNG.
DRED names a draw or a dispatch on queue `sg direct` that never completed, and a page fault at GPU VA 0x200000000, every time.
No allocation of ours, live or freed, holds that address: DRED names none, and no buffer was ever placed over it.
It may be the [4 GiB descriptor heap read](../../../../../docs/bugs-external/amd-d3d12-agility-descriptor-heap-read-4gib-high/readme.md) on this GPU.
That would be the lowest heap, read 4 GiB too high.
Unlike there, the system runtime is not known to avoid it.

## What triggers it

Every context of a process shares one device (`dx12_runtime.cc`), and each creates a direct queue of its own on it.
With `--seed 8412659765227083293`, the fault came only in runs where another direct queue was created on the device before the hardware tests' own:
- several runs, while a test made its own dx12 context beside the hardware driver;
- one run of 76, with those tests kept apart and a spare direct queue created ahead of each context's own;
- none in 90 runs with neither.
Keeping the other context alive changed nothing, and neither did turning off the BVH builder's warm-up.
Few faults back this, so the second queue is the leading suspect rather than an established trigger.

The stalls seen beside it until 2026-12-10 were other bugs, of a run with a single compute worker.
The viewer blocked that worker on a capture write it had to encode, and the tests' frame loops held it while declined frames waited on builds it had to run.
The restored-pipeline hypothesis this issue began with is not needed to explain either.

## Where it hangs

Measured on 2026-12-10 with the workaround reverted, the same seed and DRED on: it faulted in runs 16, 1 and 17 of three hunts.
Only two contexts were live at the fault: one a test made early and still held, and the hardware fixture's, made after three others were destroyed.
The fixture's heaps sat at their addresses: its CBV/SRV/UAV heap at 0x1_010E_0000 and its sampler heap at 0x1_028E_6000, both reused.
The work that never completed was its own: once a wavefront tracer's indirect dispatch, twice a draw in its first lists.
So no kernel of ours is the culprit, and no allocation of ours lies at or 4 GiB below the address.

The dx12 tests alone, with the two tests that make a dx12 context of their own early, ran 40 times without a fault, with the workaround reverted.
So the trigger needs something the full run has beyond them, the Vulkan contexts the leading suspect, as in the 4 GiB entry.

## Workaround

Every test that makes a dx12 context of its own holds `nx::config::exclusive("capture-environment")`, as the hardware driver does, so none makes its queue while the driver runs.
That does not stop one made just before the driver's.

## Left

- A standalone repro in docs/bugs-external/: the 4 GiB entry's harness, contexts churned beside steady ones, runs clean so far; DXR is what it lacks.
- Radeon GPU Detective names the faulting shader and descriptor where DRED stops, but its panel blocks AMD's vkCreateDevice in this process,
  so the full run hangs under it; the dx12 tests alone run under it, and never fault.
- Whether it is the driver's or ours, and whether sg should give every context of a device one direct queue.
