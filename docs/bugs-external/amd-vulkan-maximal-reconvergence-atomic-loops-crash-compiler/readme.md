# AMD Vulkan: two atomic loops in a maximally reconverging entry point crash the LLPC compiler

**Status:** reproduced standalone, reported to AMD; its three tests skip through sg's known issue on the affected driver.
**Filed:** with AMD on 2026-12-03 through the AMD Bug Report Tool 1.7 (Adrenalin 26.11.2), which returns no ticket number or link.
It was sent from the machine with the RDNA 2 iGPU, so its collected system data is that machine's; the report says the RX 9070 XT is in another machine.
The report carries a standalone package: `repro.cc`, the six modules as `.spvasm` and assembled, and a `cl` build script, with no Python.
A reply comes by email, if any.
**Affects:** AMD's Vulkan driver on the Radeon RX 9070 XT (RDNA 4) through its LLPC compiler: 2026.04.17 and 26.11.2 (32.0.32029.2010, 2026-11-18) alike.
Their `driverInfo` reads `2026.04.17 (LLPC)` and `26.11.2 (LLPC)`.
The same driver on an RDNA 2 iGPU, which compiles with "AMD proprietary shader compiler" rather than LLPC, creates every module.
So does Intel's driver 101.9150 on an Arc B580.
**Found by:** shaped-graphics-test on the RX 9070 XT, where two tests ended the process in `vkCreateComputePipelines` on every run:
`sg - an atomic at a nonuniform index into an SGL binding array is right in each form CHK-561 writes`
and `sg - an atomic update reaches the element of an SGL binding array a thread picks`.

## What happens

`vkCreateComputePipelines` ends the process with an access violation inside `amdvlk64.dll`.
Nothing is dispatched and nothing reaches the GPU, so the crash cannot hang the device.

The modules are SGL's own SPIR-V for CHK-561's workaround: an atomic add and an atomic min on an element of a binding array the lane picks non-uniformly.
The add goes through a loop in which one elected lane a round updates the element for every lane that picked it.
The min goes through a compare-exchange loop.
The entry point declares `MaximallyReconvergesKHR`, which SGL states wherever the device has `VK_KHR_shader_maximal_reconvergence`.

## Why it is not our bug

Both modules pass `spirv-val`, and the same modules compile on every other driver and compiler tried.
A driver that crashes in pipeline creation on a valid module is at fault whatever the module says.
`count_off.spvasm` and `tally.spvasm` are the modules exactly as shaped-graphics compiled them for the device, disassembled.
`repro.cc` depends on nothing of ours: it creates a Vulkan 1.3 device, a descriptor-buffer set layout of storage buffers, and one compute pipeline.

`run.py` creates one pipeline per row, each removing one ingredient:

| module | RX 9070 XT, LLPC | RDNA 2 iGPU | Arc B580 |
|---|---|---|---|
| `count_off` as compiled | crashes | created | created |
| `tally` as compiled | crashes | created | created |
| `count_off` without `MaximallyReconvergesKHR` | created | created | created |
| `tally` without `MaximallyReconvergesKHR` | created | created | created |
| `count_off`, the add's leader loop alone | created | created | created |
| `count_off`, the min's compare-exchange loop alone | created | created | created |

So the crash needs all three: maximal reconvergence, the subgroup leader loop, and the compare-exchange loop after it.
Each loop alone, or the pair without the execution mode, compiles.

## Reproducing it

    uv run run.py [--vendor 1002] [--name "RX 9070"]

It finds the Vulkan SDK (`$VULKAN_SDK`, then `~/tools/vulkan-sdk/<version>`) and assembles each module with `spirv-as`.
It builds `repro.cc` with clang-cl or clang++, and runs each row in a process of its own.
It exits 1 when a module as compiled crashes the driver, 0 when every module is created, and 2 when the run is inconclusive.
`--name` picks one of several devices of a vendor, `--name "Radeon(TM) Graphics"` the iGPU beside a discrete card.

## What we do about it in the tree

sg's known issue `amd-vulkan-maximal-reconvergence-atomic-loops-crash-compiler` names AMD hardware on Vulkan whose `driver_info` ends in `(LLPC)`.
Both versions measured crash, so it names the compiler rather than one release, in [known_issues.cc](../../../libs/graphics/shaped-graphics/src/shaped-graphics/context/known_issues.cc).
Both tests in [compute-sync-test.cc](../../../libs/graphics/shaped-graphics/tests/compute/compute-sync-test.cc) skip through it,
and so does `sr - an index past an element of a binding array is measured against that element` in [debug-output-test.cc](../../../libs/graphics/shaped-rendering/tests/debug-output-test.cc), whose reporting guard appends to the debug window in such loops.
Nothing changes SGL's output for that driver: a program that needs CHK-561's workaround there still meets the crash.

## What to re-check after a driver update

Run `uv run run.py` on the RDNA 4 card.
Once it exits 0, `uv run dev.py test --known-issues` runs the three tests anyway, and their passing says the entry may retire.
The known issue keeps matching every LLPC driver, so a fixed one shows only through `--known-issues` or `run.py`.
