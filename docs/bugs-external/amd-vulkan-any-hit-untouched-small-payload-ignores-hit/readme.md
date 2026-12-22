# AMD vulkan: an any-hit that never touches its payload loses the hits it accepts, when another payload is larger

**Status:** reproduced standalone, reported to AMD; worked around in SGL's SPIR-V writer (EMIT-304).
**Filed:** with AMD on 2026-12-03 through the AMD Bug Report Tool 1.7 (Adrenalin 26.11.2), which returns no ticket number or link.
It was sent from the machine with the RDNA 2 iGPU, so its collected system data is that machine's; the report says the RX 9070 XT is in another machine.
The report carries a standalone package: `repro.cc`, the modules as `.spvasm` and assembled, and a `cl` build script, with no Python.
A reply comes by email, if any.
**Affects:** AMD Radeon RX 9070 XT (RDNA 4), vulkan driver 26.11.2 on its LLPC compiler, Windows 11 Pro 10.0.26300.
The RDNA 2 iGPU beside it (driver 2026.04.17, AMD's proprietary compiler) and the Arc B580 (101.9150) run the same modules right.
**Found by:** `sr vulkan - native-spirv / sr::slug traced - a pipeline's hit group cuts the same rays with slug.decide as its any-hit`.
Every occlusion ray there reported nothing in the way; the test stops after 30 failed checks, which showed as 30 pixels of its first row with a hit.

## What happens

The pipeline has two ray types: 0 carries a payload of three words, and 1 one of a single `bool`.
Ray type 0 is only a miss here, which no ray reaches; it is in the pipeline for its larger payload.
Each of four rays of ray type 1 meets the triangle, whose any-hit accepts the hit, with `skip_closest_hit` and `accept_first_hit_and_end_search`.
So ray type 1's miss must not run, the payload keeps the `false` it went out with, and every lane stores 1.

```
pipeline                                        RX 9070 XT (LLPC)     RDNA 2 iGPU, Arc B580
----------------------------------------------  --------------------  ---------------------
ah.spvasm: the payload untouched                wrong: {0, 0, 0, 0}   {1, 1, 1, 1}
ah-touched.spvasm: loaded and stored back       {1, 1, 1, 1}          {1, 1, 1, 1}
ah.spvasm, every payload the single bool        {1, 1, 1, 1}          {1, 1, 1, 1}
```

`ah.spvasm` and `ah-touched.spvasm` differ in two instructions, an `OpLoad` of the payload and an `OpStore` of it back.
The any-hit's body is otherwise empty: it returns, which accepts the hit.

What was cut while reducing, each on its own:
- **the miss runs**: with ray type 1's miss writing `false` instead, every lane stores 1, so the accepted hit is dropped and the ray counts as a miss;
- **payload sizes**: with the occlusion payload padded to three words, it runs right; in the test that found it, a 4-word occlusion payload moved the failure to the 3-word ray type;
- **order**: the occlusion ray type first or second fails alike;
- **built-ins**: dropping the eleven unused built-ins and the attribute variable from the any-hit's interface changes nothing;
- **the rest of the pipeline**: ray type 0 needs neither a trace, a closest hit nor an any-hit of its own.

DXC's SPIR-V of the same any-hit loads and stores its payload, which is why DXC's route ran right on this driver.

## Why it is not our bug

`repro.cc` is Vulkan's headers and loader and the C++ standard library, and every module passes `spirv-val --target-env vulkan1.3`.
The Khronos validation layer reports nothing for the run.
An any-hit that does not touch its payload is valid: the payload must come back as the caller left it.

## The files

| file | what it is |
|---|---|
| `repro.cc` | the harness: one triangle, the modules given as one ray-tracing pipeline, a 4 x 1 launch, the four words read back |
| `run.py` | assembles the modules, builds the harness, runs the three pipelines on every vulkan device, prints a verdict |
| `shader.sgl` | what the modules were written from, by SGL's `sgl emit --target spirv` |
| `rg.spvasm` | the raygen: traces ray type 1, stores 1 where its payload stays `false` |
| `sky.spvasm` | ray type 0's miss, of the three-word payload |
| `open_sky.spvasm` | ray type 1's miss, which sets the `bool` |
| `ah.spvasm`, `ah-touched.spvasm` | ray type 1's any-hit, without and with the load and store of its payload |

The pipeline's layout, which `repro.cc` builds as SGL's modules declare it:
- set 0 binding 1 is a storage buffer of four ints, the result;
- set 3 binding 22 is a uniform buffer whose first `uvec4` holds the top level's device address in `.xy`;
- two misses and two triangle hit groups, one per ray type: ray type 0's group is empty, ray type 1's holds the any-hit;
- a recursion depth of 1.

## Reproducing it

    uv run run.py [--vulkan-sdk <dir>]

It needs the Vulkan SDK (for `spirv-as`, the headers and the loader), found through `--vulkan-sdk`, `$VULKAN_SDK` or `~/tools/vulkan-sdk/<version>`.
It exits 1 when an AMD device runs the untouched any-hit wrong and both controls right, 0 when every AMD device runs all three right, and 2 when the run is inconclusive.

By hand:

    spirv-as --target-env vulkan1.3 ah.spvasm -o ah.spv     (and rg, sky, open_sky, ah-touched likewise)
    clang-cl /O2 /std:c++20 /EHsc /MD /I%VULKAN_SDK%\Include repro.cc /link /LIBPATH:%VULKAN_SDK%\Lib vulkan-1.lib
    repro.exe raygen=rg.spv miss=sky.spv miss=open_sky.spv hit=-,- hit=-,ah.spv --device "RX 9070" --expect 1

`--device` takes a substring of the device's name, `--device-index` its position in `vkEnumeratePhysicalDevices`.

## What we do about it in the tree

EMIT-304: SGL's SPIR-V any-hit loads its payload and stores it back as its body begins, on every vendor, as DXC's does.
`writer::touch_payload` in shaped-graphics-language's SPIR-V writer is the one place, and it names this directory.

## What to re-check after a driver update

Run `uv run run.py`.
Once it exits 0 on every AMD driver we care about, EMIT-304 may go, and `spirv-emit-test.cc`'s test of it with it.

## Draft upstream report

The report filed with AMD on 2026-12-03 grew from this draft, with the controls' results inline.

**Title:** Vulkan (LLPC): an any-hit shader that does not access its payload drops accepted hits when another payload in the pipeline is larger (RX 9070 XT, 26.11.2)

**Environment:** Radeon RX 9070 XT, Adrenalin 26.11.2, vulkan driver with the LLPC compiler, Windows 11 Pro 10.0.26300.

**Summary:**
A ray-tracing pipeline has two ray types whose payloads differ in size: 12 bytes and 4.
Ray type 1, the smaller, has a triangle hit group with an any-hit shader that only returns, so it accepts every hit without accessing its payload.
Tracing ray type 1 with `SkipClosestHitShader | AcceptFirstHitAndEndSearch` against a triangle it meets runs ray type 1's miss shader, as though the hit were ignored.
Adding `OpLoad` of the payload and `OpStore` of it back to the any-hit gives the right result, as does making every payload 4 bytes.
An RDNA 2 iGPU on AMD's proprietary compiler and an Intel Arc B580 run the same modules right.
All modules pass `spirv-val`, and the validation layer is silent.

**Steps:** `uv run run.py`, or assemble the modules and run `repro.exe raygen=rg.spv miss=sky.spv miss=open_sky.spv hit=-,- hit=-,ah.spv --device "RX 9070" --expect 1`.

**Expected:** `values {1, 1, 1, 1}`: the any-hit accepts, so the miss does not run.

**Actual:** `values {0, 0, 0, 0}`: the miss runs for every ray.

**Attachments:** this directory; `ah.spvasm` and `ah-touched.spvasm` show the two-instruction difference.
