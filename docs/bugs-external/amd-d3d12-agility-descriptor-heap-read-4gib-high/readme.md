# AMD D3D12 on the Agility SDK: with Vulkan in the process, a read of a live descriptor heap lands 4 GiB above it

**Status:** not reduced: the standalone harness here runs clean so far; not filed; worked around in shaped-graphics by keeping this driver on the system runtime.
**Affects:** AMD Radeon iGPU (RDNA 2), D3D12 driver 32.0.21042.62, on the Agility SDK 1.620, Windows 11 Pro 10.0.26300.
The RX 9070 XT (RDNA 4, 32.0.32029.2010) was not seen to fault, and neither was any other GPU.
**Found by:** `shaped-graphics-test` on the iGPU, which lost its dx12 device within seconds in about half of its runs.
The reduction is shelved, with the workaround in place, so this entry is the whole record; no issue tracks it.

## What happens

The dx12 device is removed with `DXGI_ERROR_DEVICE_HUNG`.
DRED reports a GPU page fault at an address it matches to a live shader-visible CBV/SRV/UAV heap, `sg CBV/SRV/UAV heap`.
With every heap's range logged, the address is that heap's own, 4 GiB too high:

```
page fault at          the live heap it belongs to             offset into it
---------------------  --------------------------------------  --------------
0x2_0365_4000          [0x1_0365_0000, 0x1_03E5_0000)          0x4000
0x2_02DD_6000          [0x1_02DD_0000, 0x1_035D_0000)          0x6000
```

Every fault in eleven hung runs has the high dword 2, and every heap, D3D12's and Vulkan's descriptor buffers alike, sits at 1.
Both times, the heap was that of the second dx12 context, created after the second Vulkan context's descriptor buffer.
Nothing Vulkan allocated lies at that address: its buffers sit at high dwords 3 and 4.
DRED's breadcrumbs show only lists that never started; the driver runs a faulting list to its end, so the culprit is among the completed ones, which hold dispatches and draws.

The trigger, from `shaped-graphics-test`'s backend fixtures on the iGPU, each run bounded at 180 s:

```
the process holds                                                          runs that lost the device
-------------------------------------------------------------------------  -------------------------
dx12 on the Agility SDK and vulkan contexts, the whole binary               4 of 8
dx12 on the Agility SDK and vulkan contexts, the backend fixtures only      7 of 14
dx12 on the system runtime and vulkan contexts, the backend fixtures only   0 of 12
dx12 alone on the Agility SDK, its four fixtures                            0 of 6
the dx12 hardware fixture alone; the dx12 native-dxil fixture alone         0 of 7; 0 of 6
```

The rate is not stable: later the same afternoon the backend fixtures lost the device in 1 of 24 runs, with DRED armed and without.
The early runs shared the machine with other builds, so load is the likely difference; it is not measured.
At that rate a pair of fixtures says little: dx12 hardware with vulkan ran 0 of 8, and both dx12 hardware fixtures with vulkan 0 of 8.

## Why it is not our bug

shaped-graphics never forms a descriptor address with a high dword of its own: a table is `GetGPUDescriptorHandleForHeapStart()` plus an index times the increment.
A 4 GiB step would need an index past 134 million.
The same binary, the same tests and the same heap placement run clean on the system runtime, and clean on the Agility SDK without a Vulkan device beside it.
shaped-graphics never evicts a resource, so a live heap has no way to lose its mapping on our side.

## What the harness tried

`repro.cc` is D3D12, Vulkan and the C++ standard library.
Two D3D12 contexts share one device, each with sg's heap size of 262,144 descriptors, and work through tables spread across the whole heap.
Each iteration of a context records one list with three users of its heap, each checked on readback:
- a compute dispatch reading and writing buffers through a table;
- a clear and a draw whose pixel shader reads a buffer through the same table;
- an inline ray query against a TLAS, its SRV and output UAV in a table at another slot.
Two Vulkan devices on the same adapter allocate and free buffers in a loop, and bind a fresh descriptor buffer each round.
Each round records the same three users through it, each checked on readback:
- a compute dispatch;
- a draw through dynamic rendering, whose fragment shader reads a buffer;
- an inline ray query against a TLAS, its acceleration structure and output buffer in the descriptor buffer.
It reproduces the address layout: Vulkan's descriptor buffers interleave with the D3D12 heaps in the same window, as in the test binary.
None of these has faulted in 60 s, about a million iterations each, nor the full harness in 120 s and 1.5 million:
- the system runtime and the Agility SDK;
- compute alone, and compute with the draw and the ray query;
- FXC's bytecode and DXC's DXIL;
- one D3D12 context and two, heaps kept and heaps replaced every 500 dispatches;
- D3D12 first and Vulkan first;
- plain Vulkan buffers and descriptor buffers.

`VK_EXT_device_address_binding_report` reports almost nothing on this driver, six binds in a run of eighty thousand allocations, so the harness checks Vulkan's addresses itself.
What the test binary does beyond this is wide: ray-tracing pipelines, copy queues, many pipelines, and many more allocations of each kind.
With Vulkan drawing and tracing too, the full harness ran clean on the Agility SDK in four runs of 120 s, each about 700,000 D3D12 iterations and 30,000 Vulkan rounds.
Two of them kept the defaults, one kept its heaps (`--one-heap`), one churned plain Vulkan buffers (`--plain-buffers`).

### On the RX 9070 XT

shaped-viewer's tests fault on the RX 9070 XT too, at GPU VA 0x2_0000_0000 every time: `bug-sv-gpu-hang-first-run-restoring-raster-blobs`.
The device hangs in the first lists of a context created while another context and its direct queue were live,
its heaps placed at the addresses of contexts already destroyed.
The harness gained `--churn`, contexts created, used and destroyed over and over beside the steady ones, each with a sampler heap and two copy queues.
None of these has faulted on that GPU, the Agility SDK 1.620 and driver 32.0.32029.2010, in 120 s each:
- the harness as it was, about 400,000 D3D12 iterations;
- `--churn 2 --no-vulkan`, 3,367 contexts made;
- `--churn 2` with Vulkan, 2,478 contexts made;
- `--churn 2` with Vulkan, the sampler heaps and the copy queues, 2,104 contexts made.
What it still lacks of shaped-viewer is above all DXR: state objects, shader tables and their local root arguments.

## The files

| file | what it is |
|---|---|
| `repro.cc` | the harness; its header lists the switches that select each variant above |
| `run.py` | builds the harness and runs it, by default for 60 s on the Agility SDK |
| `cs.hlsl`, `cs.dxil` | the D3D12 compute shader, and its DXIL from `dxc -T cs_6_0 -E main` |
| `raster.hlsl`, `vs.dxil`, `ps.dxil` | the draw, from `dxc -T vs_6_0 -E vs` and `dxc -T ps_6_0 -E ps` |
| `rq.hlsl`, `rq.dxil` | the inline ray query, from `dxc -T cs_6_5 -E main` |
| `add.comp`, `add.spv` | the Vulkan compute shader, and its SPIR-V from `glslangValidator -V --target-env vulkan1.3` |
| `draw.vert`, `draw.frag`, `draw-vert.spv`, `draw-frag.spv` | the Vulkan draw, from the same command |
| `rq.comp`, `rq-comp.spv` | the Vulkan inline ray query, from the same command |

## Reproducing it

    uv run run.py --agility <dir holding D3D12Core.dll>

It exits 1 when the harness reports a device removal, wrong values or a Vulkan buffer inside a live D3D12 range, 0 when it runs clean, and 2 when the run is inconclusive.
The original reproduces through shaped-graphics:

    SC_GPU="Radeon(TM) Graphics" SC_DX12_RUNTIME=agility uv run dev.py test "libs/graphics/shaped-graphics/tests/backends/*-entry.cc"

## What we do about it in the tree

`default_runtime` in shaped-graphics' `dx12_runtime.cc` keeps this AMD driver, 32.0.21042.62 by its DXGI user-mode version, on the system runtime, as it keeps Intel's.
It costs that GPU SM 6.9, shader execution reordering and DXR 1.2; `SC_DX12_RUNTIME=agility` asks for the Agility SDK anyway, and is how to re-check.

## What to re-check after a driver update

Any other driver version runs on the Agility SDK again by itself, since the workaround is keyed to 32.0.21042.62.
Run the original's command above, without `SC_DX12_RUNTIME`, ten times; if it never loses the device, the workaround may go.
