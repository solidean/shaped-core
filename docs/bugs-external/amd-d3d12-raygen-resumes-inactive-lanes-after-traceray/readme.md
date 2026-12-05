# AMD D3D12: after a TraceRay, a raygen resumes lanes that were not on it, and they run on with stale registers

**Status:** reduced to a standalone repro by the engine's team on 2026-12-04, kept with them, not in this folder; seen in a downstream engine, not in shaped-core; reported to AMD.
**Filed:** with AMD on 2026-12-04 through the AMD Bug Report Tool 1.7, which returns no ticket number or link; a reply comes by email, if any.
It was sent from our machine with the engine team's package attached unchanged, so its attached system information is the RDNA 2 iGPU's; the report says so and names the RX 7900 XTX.
The reduction does not reproduce on our RDNA 2 iGPU (below).
**Affects:** AMD D3D12 driver 32.0.32029.2010 (Adrenalin 26.11.2) on a Radeon RX 7900 XTX (RDNA 3, Navi 31, device 0x744C), Windows 11 10.0.26300.
Also driver 32.0.31041.1004 on a Radeon RX 9060 XT (RDNA 4, Navi 44, device 0x7590), Windows 11 10.0.26200, in a different form.
Both through Agility SDK 1.619.6, a DXR state object pipeline and DispatchRays, shaders from DXC 1.9.2609.
The same frame is identical run to run through Vulkan on the same GPU, and on NVIDIA and Intel.
**Found by:** a downstream engine's GPU tests, which render a small scene twice and compare the results bit for bit.
shaped-core has not reproduced it, and nothing in our tree works around it.

## What happens

On the 7900 XTX, the engine's D3D12 ray-tracing frame comes out different each run, from the same inputs and the same DXIL.
30 to 120 of its 24,576 color values differ, and which ones changes from run to run.
The differences are single pixels, slightly off, in several outputs that derive from one raygen: one that traces paths through glass and adds their light to what the pixel holds.
Taking parts of the scene out shrinks the difference, but every frame with glass in it still differs.

The RDNA 4 form, the engine team's earlier finding, looked different: whole 8x4 tiles, one wave32 each, lost all their stores.
RDNA 3 was unaffected on the older driver of that finding, and is affected on 32.0.32029.2010.

## The reduction: 12 shader exports

The engine's team reduced it on 2026-12-04 to one D3D12 program, one HLSL file and a `cl` build script, with no data files and no prebuilt DXIL.
It compiles the shaders at run time with DXC 1.9.2609 (`-T lib_6_6 -O3`) and dispatches 96 x 64 rays 20 times from identical inputs.
166 raygen invocations each add `(0, 0, 0, 1)` to their own pixel; every other one returns at once.

The trigger they found is the state object's export count: from 12 shader exports on, the fault appears, and at 11 it does not.
The extra exports are never reached: copies of the closest hit in hit groups of their own, or copies of the callable, alike.
At 12 every one of the 166 stores lands at pixel (0, 0), so `DispatchRaysIndex()` held across the `TraceRay` calls comes back as (0, 0), and the racing read-modify-writes differ from run to run.
In the engine, a raygen in a state object of 28 exports gives correct, identical results when a captured dispatch is replayed with the state object cut to 10 or 11 exports.

The count is necessary but not sufficient: six small raygens with 12 or more exports ran correctly.
This one also needs a small local array that bounds a loop, two first traces, a clip-plane test around each `TraceRay`, and a callable parameter of 16 words or more (it uses 54).
Their workaround below, at 12 exports, only hides the fault there: the early-out test read again at the wrong pixel fails, so nothing is stored at all.

| arm | RX 7900 XTX (RDNA 3), 32.0.32029.2010 | Radeon iGPU (RDNA 2), 32.0.21045.29003 |
|---|---|---|
| 12 exports, the extra ones closest hits | all 166 stores at (0, 0), 19 of 19 dispatches differ | correct, 0 of 19 differ |
| 11 exports | correct | correct |
| 12 exports, the extra ones callables | as the first arm | correct |
| the workaround, 12 exports | nothing stored, 0 of 19 differ | correct |
| the workaround, 11 exports | correct | correct |

On the RDNA 2 iGPU (Adrenalin 26.11.2, Agility SDK 1.621.0, DXC 1.9.2609), 13, 16, 21, 28, 40 and 64 exports were correct too, on 2026-12-04.
So the RDNA 2 iGPU on that driver does not take the path that breaks, at any count tried; whether it lacks the fault or the threshold is elsewhere there is not known.

## The mechanism they caught

The raygen at fault has this shape, cut down; most lanes of a wave beside a pane return at the first line, and the others trace.

```hlsl
RaytracingAccelerationStructure gScene  : register(t0);
RWTexture2D<float4>             gDirect : register(u0); // read, then written

[shader("raygeneration")]
void EarlyReturnShape()
{
    const uint2 loc = DispatchRaysIndex().xy;
    if (!Covered(loc))                            // reads two texels; false: the lane returns
        return;
    const float3 light = TracePaths(loc);         // a loop of TraceRay
    gDirect[loc] = gDirect[loc] + float4(light, 0.0);
}
```

At one pixel, `Covered` is false in every run: its inputs read back as the same bits each time, so its lane returns at the first line.
Yet a probe storing `float4(loc, 7, 1)` in place of the sum found exactly that value at that pixel after the dispatch: the returned lane ran the store.
Without the probe the lane stores whatever its registers hold, another value each run.
A global barrier before every DispatchRays changes nothing; the value is overwritten inside the dispatch.

So the driver, after a TraceRay, brings back lanes that were not active on it, a lane that already returned from the raygen included, and they run the code after it with stale registers.
That AMD's "Indirect" ray-tracing mode or dynamic VGPRs are involved is the engine team's hypothesis, among the questions below, not something measured.

## Which raygen shapes are at risk

On both GPUs a raygen is safe when nothing but its output stores follows its last TraceRay.
Any other work there is at risk: a UAV or SRV read, a loop of buffer reads, an atomic, or arithmetic on state live across the ray.

At risk, the shape that failed on RDNA 4:

```hlsl
[shader("raygeneration")]
void PathLost()
{
    const uint2 loc = DispatchRaysIndex().xy;
    Payload p = (Payload)0;
    float3 light = 0;
    for (uint bounce = 0; bounce < kBounces; ++bounce)
    {
        TraceRay(gScene, RAY_FLAG_NONE, 0xFF, 0, 0, 0, BounceRay(loc, bounce), p);
        light += p.radiance;
        if (p.hitT < 0.0)
            break;
    }
    const float4 before = gDirect[loc];         // a UAV read after the last TraceRay
    light += CacheLookup(gCache, p);            // a loop of buffer reads
    light = LimitFirefly(light);                // arithmetic on live state
    gDirect[loc] = before + float4(light, 1.0); // the store that is lost
}
```

Safe on RDNA 4: every read and cache write moved before the first TraceRay, nothing but stores after the last one, and the cache lookup moved into a compute pass after DispatchRays.
That passes every run on the 9060 XT, at the cost of an extra pass and 20 bytes a pixel.
It is not enough on RDNA 3, since `EarlyReturnShape` above already ends in nothing but a store and still fails there.

## Their workaround

Every value is computed and every UAV read first.
Then one empty TraceRay, which meets no instance (mask 0, TMax 1e-6) and runs only the miss shader.
Then the early-out test again, read from memory rather than kept in a register, so a lane brought back returns.
Then nothing but the store.

```hlsl
    // ... the paths traced as in EarlyReturnShape, then every value computed and read:
    const float4 result = gDirect[loc] + float4(LimitFirefly(light), 0.0);
    RayDesc empty = (RayDesc)0;
    empty.Direction = float3(0.0, 1.0, 0.0);
    empty.TMax = 1.0e-6;
    Payload unused = (Payload)0;
    TraceRay(gScene, RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES, 0 /* mask: no instance */, 0, 0, 0, empty, unused);
    if (!Covered(loc))                            // again, from memory: a lane brought back returns
        return;
    gDirect[loc] = result;                        // nothing but the store
```

Neither half alone is enough.
Timed on the 7900 XTX at 1920x1080, 5 frames to warm up, then the median of 40:

| variant | ray tracing time | differing values |
|---|---|---|
| neither | 49.4 ms | 30 to 120 |
| empty ray only | 50.4 ms (+1.0 ms, +2.1%) | 3 (one pixel) |
| empty ray in all eight raygens of the frame | 51.3 ms (+1.9 ms, +3.9%) | 3 (one pixel) |
| test again only | not timed | 16 to 95 |
| empty ray and test again | 49.5 ms (+0.1 ms, +0.2%) | none |

With both, every bit-for-bit test that failed passes, twice in a row.
The engine ships it for AMD on D3D12 alone, behind a flag.
Whether it removes the fault or only makes it rarer is not known; it is one of the questions their draft asks AMD.

## Why it is probably not their bug, nor ours

Each of these was checked on the 7900 XTX, and the frame still differed:
- the latest driver at the time, 32.0.32029.2010;
- every register a stage reads bound, every unbound slot given a null view of its kind, per-lane texture indices marked `NonUniformResourceIndex`;
- a root constant of 1, 2 or 3 dwords put first in a root signature of descriptor tables, shifting every table pointer;
- a 256 KB stack through `SetPipelineStackSize`, a 64-byte payload instead of 36, recursion depth 2 instead of 1 (`GetPipelineStackSize()` returns 0, as on RDNA 4);
- the pipeline built whole or from collections;
- a global barrier before and after every DispatchRays;
- every inline ray query in the trace's library stubbed out;
- each any-hit's random seed taken from its own hit, so any-hit order cannot matter.

With every buffer and UAV texture filled with garbage at first use, the frame is still identical on NVIDIA and Intel, so it reads nothing uninitialized.
The probe above shows a lane that returned writing a store, which no valid execution of the shader allows.

A small synthetic DXR test shaped like the faulty raygen (loops of rays, two callables, an array live across them) is identical run to run, so the trigger needs more than that shape.
The reduction above found what was missing: 12 or more exports in the state object.

## The questions their draft report asks AMD

1. Is it known that the Indirect ray-tracing mode resumes lanes after a TraceRay that were not active on it, and which driver brought it to RDNA 3?
2. Is an empty TraceRay followed by re-testing the lane's condition from memory a sound workaround, or does it only make the fault rarer?
3. Is there a supported way to keep a raygen out of Indirect mode or dynamic VGPRs?
4. Which shapes should a raygen avoid meanwhile: an early return before a TraceRay, a TraceRay in a branch some lanes skip, a loop some lanes leave early?

## What a reproduction needs from the engine's team

Their repro is the engine's own test, which nobody outside the team can run or reduce, and AMD needs a standalone one too.
What to ask them for:

1. One D3D12 program depending on D3D12, DXGI and the Agility SDK alone, building a state object of the one raygen with its miss and hit shaders.
   It dispatches the same rays several times, compares the outputs bit for bit, and exits 1 when they differ and 0 when not.
2. The raygen's HLSL in one file, the exact `dxc` command line, and the compiled DXIL, so no one needs their DXC build.
3. The data it reads, dumped to files: the geometry for the acceleration structure and the starting contents of every UAV and SRV.
4. Two DXIL variants that differ only in the workaround, the empty TraceRay and the re-read early-out test, to pin the resumed-lane claim to one change.
5. The probe variant that stores `float4(loc, 7, 1)`, and the pixel it lands on, since it is the direct evidence of the mechanism.
6. How often each run differs on each GPU and driver: RDNA 3 on 32.0.32029.2010 and on the older driver, RDNA 4 on both, and Vulkan and NVIDIA as controls.
7. RGP captures of a differing dispatch, which AMD can read further than anyone else.

Their synthetic test shaped like the raygen does not fail, so the trigger needs something of the real shader or scene.
So the reduction is theirs to make: cutting the real shader and scene down one part at a time, keeping each cut that still differs, rather than building up from a toy.

## What it means for us

shaped-core's dx12 ray tracing, SGL's raygen emit and shaped-viewer's path tracer on it, has not been seen to hit this.
That says little: our AMD testing has been on an RDNA 2 iGPU and an RX 9070 XT (RDNA 4), and none of it on RDNA 3 or on the drivers named above.
Our raygens may also simply lack the trigger; that is untested.

A test that could catch it would need:
- a raygen with an early return before a loop of TraceRay, where a wave's lanes split between returning and tracing;
- a read-modify-write store after the last TraceRay;
- the output compared bit for bit across runs, on D3D12 on RDNA 3 or RDNA 4 with the drivers above.

If it shows up, this entry gains a known issue in sg's `known_issues.cc` and the workaround above becomes a candidate for SGL's raygen emit.

## What to re-check after a driver update

The reduction is the engine team's and is not in this folder; on an RDNA 3 or RDNA 4 machine, ask them for it and run its five arms.
If AMD answers or a later driver ships a fix, record it here; once shaped-core has a test of the shape above, that test is what retires the entry.
