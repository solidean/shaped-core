# Intel D3D12: the same additive blend sums to different images from one draw to the next

**Status:** open, not yet filed upstream; no workaround in shaped-core, and Quest3D allows the noise in its two twin tests that hit it.
**Affects:** Intel Arc B580, driver 32.0.101.9175, Windows 11; an RTX 5080, an AMD Radeon iGPU and WARP are not affected.
**Found by:** Quest3D's fire and fountain particle passes, whose SGL and HLSL twins kept differing on the Arc in the strict bake, where they must be bit-identical.
The HLSL twin alone gave different images from one run to the next.

## What happens

The same draw is repeated sixteen times in one command list, each time into a target cleared to zero.
It is the same pipeline and the same quads every time.
Overlapping quads are summed by a One + One blend into an `R16G16B16A16_FLOAT` target.
Each quad's colour is constant, made in the vertex shader from the quad's index; the pixel shader only passes it on.

D3D12 blends primitives in the order they are drawn, within a draw and across draws, so every image must come back the same.
On the Arc B580 every repeat differs from the first, in about one drawn texel in six, by up to 2 ULPs of a half.

What isolates it is that the writes themselves arrive in order:

- **Blending off:** every image is the same, so the last quad over a texel is always the same one.
- **Whole-number colours:** every image is the same, since a half holds their sums exactly in any order.
- **Max:** every image is the same, since a max gives one result in any order.

Only a sum that rounds varies.
So the Arc groups the additions differently from one draw to the next, as `(dst + a) + b` one time and `dst + (a + b)` the next.
Probably the blend unit combines pending fragments of a texel before adding them to the target.
A draw call per quad changes nothing, so the grouping crosses draw calls too.

## Why it is not our bug

`repro.cc` is D3D12, DXGI and the C++ standard library; the shader is HLSL compiled by the Windows SDK's dxc.
The DXIL is one and the same for every draw and every adapter, and the values it blends are the same bits every time.
So a texel that comes back different from the same draw is the hardware's or the driver's.

`uv run run.py` runs each configuration on the high-performance adapter (`--adapter NAME` picks another) and on WARP.
Sixteen draws, 512 quads, a 256 × 256 target:

```
configuration               Arc B580                      RTX 5080   AMD iGPU   WARP
--------------------------  ----------------------------  ---------  ---------  ----
add, half target            ~10400 texels, up to 2 ULPs   same       same       same
add, float target           ~10800 texels, up to 4 ULPs   same       same       same
add, a draw call per quad   ~7700 texels, up to 2 ULPs    same       same       same
add, 8 quads                ~310 texels, up to 1 ULP      same       same       same
add, 7 quads                same                          same       same       same
add, whole numbers          same                          same       same       same
max                         same                          same       same       same
no blend                    same                          same       same       same
```

Texel counts are the most any draw differs in from the first, of 57760 drawn (32710 at 8 quads), and vary from run to run.
Seven quads are the fewest that never show it in this layout, over 256 draws; eight show it in every run.
The RTX 5080 ran driver 32.0.16.2147 and the AMD iGPU 32.0.21045.29003, both in the same machine as the Arc.

## Reproducing it

    uv run run.py

It exits 1 when the hardware adapter's additive blend into a half target gives different images from the same draw while WARP's does not, and 0 when it does not.

## What we do about it in the tree

Nothing in shaped-core works around it, and no spelling of the blend we know of avoids it short of not blending a sum.
A test that compares two renders of additive blending bit for bit fails on the Arc for no fault of its own.

Quest3D's fire and fountain twin tests allow the noise on Intel's D3D12 driver alone, in their strict bake:
`core/gfx/test/pipeline/particle_effects_twin_test.cpp` (FireEffectRenderRoutine) and
`core/gfx/test/pipeline/particle_effects_2_twin_test.cpp` (FountainEffectRenderRoutine), each naming this directory.

## What to re-check after a driver update

Run `uv run run.py`.
Once it exits 0, Quest3D's two Intel-only strict tolerances above can go, and this directory with them.
