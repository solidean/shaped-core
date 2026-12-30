# clean-simd design

The decisions behind clean-simd, each with the reason it was taken and what would reopen it.

## The driving consumer

An 8-wide BVH: every node stores eight child boxes as six planes of eight floats, and a query tests all eight branch-free.
That layout is fixed by the data structure, not by the machine.
So `f32x8` must exist, behave the same and occupy the same bytes on SSE, AVX2, AVX-512, NEON, wasm and plain C++.
And one shipped x64 binary must run on every CPU with AVX2 while using AVX-512 where the CPU has it.

## Every type is templated on a kernel

`cimd::simd<T, N, K>`, with `K` one of `scalar`, `sse2`, `sse42`, `avx2`, `avx512`, `neon`, `simd128`.

**Why not one ISA per build.**
A per-build choice — the compiler's flags pick one tier, every symbol in a tier-named namespace — gives the simplest spelling and was rejected outright.
One binary has to hold several kernels, and only a type parameter lets one algorithm be instantiated for each.

**`cimd::local` is explicit.**
It names the best kernel the TU's flags allow, and lives in `local.hh`.
There is no default argument: one makes it too easy to depend on the local kernel from inside code that is meant to stay templated.

**A kernel's code compiles only where the TU's flags allow it.**
On clang and GCC an intrinsic compiles only in a function whose target includes its ISA.
A template instantiation takes its target from where the template is *defined*, not from where it is called.
So each kernel's generated header, its register layer, is guarded by `CIMD_HAS_<KERNEL>`, and using a kernel without one is a `static_assert` in that layer's primary template.
MSVC accepts any intrinsic anywhere, so a build on Windows alone does not show a kernel compiled outside its target.

**No type means two things in one program.**
One program holds TUs compiled with different flags, so nothing a header declares may depend on them ([basic.def.odr]/14, and [temp.constr.atomic]/3 for a constraint).
`simd<f32, 16, avx512>` is therefore the same specialization in every TU, constrained only on its shape.
A kernel TU adds declarations the floor's TUs lack, its `impl::reg` specializations, and changes none.
A trait saying whether the TU allows a kernel would break this, so `CIMD_HAS_*` are macros and there is no such trait.
`cimd::local` does depend on the flags, which is why it has a header of its own that `all.hh` leaves out.
No compiler or linker diagnoses it.

## Runtime dispatch

`cimd_dispatch(<target> NAME … HEADER … FUNCTION …)` and `CIMD_DISPATCH(name)(args…)`, in `dispatch.hh`.
The algorithm is an ordinary `template <class K>` function in an ordinary header, and nothing else is annotated.
Kernels at or below the build's floor are instantiated in the target itself.
Each kernel above it gets a generated TU compiled with that kernel's `-march`, in a static library linked behind the target.
The table picks, once per process, the best kernel `cc::get_cpu_features()` says the CPU runs, and logs it at info in domain `cimd`.
`cimd::force_kernel` pins one per thread, for tests and benchmarks, and `CIMD_DISPATCH_KERNEL(name)` says which kernel a call runs.
A force costs nothing while no thread holds one: the dispatch path reads one relaxed counter inline, and the thread-local only when it is non-zero.

**Why not compile everything at the highest level.**
The compiler spends a `-march` flag in every function it emits.
At `x86-64-v4` a plain AABB loop with no intrinsics in it became `vscatterqps` with k-register masks, which faults on an AVX2 CPU before any dispatch is reached.
So the library compiles at the floor, and only a kernel's own code may be compiled above it.

**Why not a lambda or an attributed entry in one ordinary TU.**
With clang 22 under `-mavx2`, four spellings fail the same way:

- an entry function carrying `__attribute__((target("avx512f,…")))` that calls `algo<avx512>`;
- the same entry with `flatten`;
- a generic lambda inside it;
- an explicit instantiation inside a `#pragma clang attribute` target region.

The error is "always_inline function 'add' requires target feature 'avx512f', but would be inlined into function 'algo' that is compiled without support for 'avx512f'".
A template instantiation takes its target from where the template is defined.
Dropping `always_inline` compiles, and turns every op into an out-of-line call with its `__m512` passed through memory.
Only MSVC accepts the one-TU form, because it compiles any intrinsic anywhere.

**Why the kernel TUs live in a static library.**
A TU compiled with a kernel's flags emits every inline function it uses — clean-core's, typed-geometry's — under the same name the floor's copy has, and the linker keeps one program-wide.
Measured with two TUs each emitting `inline int which()` (floor returns 1, kernel 2), linked by clang-cl's objects, and by clang 22's for x86_64-linux-gnu:

| link line | both callers get |
|---|---|
| lld-link `main floor kernel` | 1 |
| lld-link `main kernel floor` | 2 |
| link.exe `main floor kernel` | 1 |
| link.exe `main kernel floor` | 2 |
| lld-link `main floor k.lib` | 1 |
| link.exe `main k.lib floor` | 1 |
| ld.lld `main floor k.a` | 1 |
| ld.lld `main k.a floor` | 2 |
| ld.lld `main k.a floor.a` | 2 |
| ld.lld `main floor.a k.a` | 1 |

The first copy seen wins.
On COFF (lld-link, link.exe) a library member is seen only after every object, so the floor's copy wins even with the library listed first.
ld.lld pulls a member as soon as one of its symbols is pending, so there the command-line order decides.
CMake always puts the target's own objects first, which is what keeps the floor's dispatch TU ahead of the kernel library.
That leaves one hole on every linker: an inline function the kernel TU uses that no floor *object* emits but a floor *library* does, where the pull order decides.
`cimd_check_link_map(<executable>)` checks it: the final link writes a map, and any code symbol a kernel object supplied without that kernel's type in its mangled name fails the build.
A dispatching consumer must call it on each final executable, since a library cannot see the link it ends up in.
GNU ld (BFD) and ThinLTO were not measured; the kernel libraries opt out of interprocedural optimization.

**Why no non-template inline helper in a dispatched header.**
The floor's dispatch TU always instantiates `fn<scalar>`, so any helper that floor code reaches has a floor copy, and that copy is the one kept.
The only helper left with a single, kernel-compiled copy is one reached from kernel code alone.
It is harmless at run time, since only that kernel calls it, but the link-map check cannot tell it from a kernel copy that won, and fails the build.

**Alternatives kept on record.**
Brackets around every K-templated definition — a `#pragma` target region per kernel, compiled by a define rather than a flag — are safe without relying on any linker.
They are the fallback if the map check proves noisy.
Localizing every kernel-TU symbol except `cimd_entry_*` on ELF — a partial link with `ld -r`, or `objcopy --keep-global-symbol` — would make the collision structurally impossible on Linux and Android.
COFF has no equivalent, so the map check is needed anyway.
Building the whole library once per level, as separate shared libraries with a loader, needs no dispatch in the source at all, at the price of shipping the binary twice.

## Native widths below, fixed widths on top

Each kernel has a register layer, `impl::reg<T, K, Bits>`, generated per element and register width: one static function per operation.
The fixed layer, `simd<T, N, K>`, is generated per element and **register count**, not per kernel.
Its code depends only on how many registers the type spans, so `simd<f32, N, K>` with two registers is the same text whether they are SSE, NEON or 128-bit arrays.
It is a partial specialization constrained on `impl::reg_count<T, N, K>`, which keeps `simd` a real class template and keeps `template <class K> f(f32x8<K>)` deducible.

**Flat up to eight registers, looped above.**
Up to eight registers every operation is written out once per register, with no loop and no index sequence, so a debug build pays one call per operation.
`shuffle` and `permute` are the exception: they store the value, pick its lanes one by one, and reload it, as [Moving lanes](#moving-lanes) says.
Above eight, one more specialization per element loops over the registers, with the same results: reductions pair register `r` with `r + R/2` before reducing within one, which is the same lane order.
`T::is_loop_free` is the compile-time fact that says which a type got, so a hot path that must stay flat asserts it.
A type is at most 64 KiB, which keeps every bit count in an `int`; past that it is a buffer, not a value.

**The scalar kernel's register is a 128-bit array**, so every kernel has a native width of at least 128 bits and fixed types start at 128 bits.
A narrower type (`f32x2`) is an addition for when a caller wants one.

## One layout on every kernel

`sizeof == N * sizeof(T)`, `alignof == min(sizeof, 64)`, lane `i` at byte `i * sizeof(T)`, trivially copyable.
Left to itself, alignment follows the register: `f32x8` would be 32-aligned on AVX2 and 16-aligned on SSE.
A node struct would then change padding between builds — wrong the moment it is written to a file, cached, sent to another process or uploaded to a GPU.

`cimd::storage<T, N>` is the kernel-free form a data structure holds.
A BVH built once and queried by whichever kernel the CPU picked cannot type its nodes on a kernel, so the nodes hold storage and each kernel converts implicitly, with one aligned load or store.

## Masks are opaque

A comparison returns `cimd::mask<LaneBits, N, K>` (`m32x8<K>`), one type per lane width, so a float comparison can select integers.
A mask has `& | ^ ~`, `select`, `bits`, `any`, `all`, `none` and `from_bits` — and no `&` with a value type, no lane access and no layout guarantee.

That is what lets the `avx512` kernel keep it in a k-register.
Measured with clang under `-march=x86-64-v4`, `mask.select(v, 0)` compiles to one zero-masked move, while `v & mask` has to rebuild a vector from the k-register first (`vpmovm2d`).
On AVX2 both are the same `vandps`.

`any()` sits beside `bits()` because NEON has no movemask: `bits()` costs about four instructions there and "any lane set" one `vmaxvq`.

## The operator rule

An operator exists where every reference kernel — AVX2, NEON and SIMD128 — implements it as one instruction or at most three lane-wise ones, such as a sign flip and a compare.
Below the reference kernels (SSE2, SSE4.2, scalar) the operator exists anyway and is emulated however it must be.
Every operator has a member twin (`add`, `mul`, `lt`, …), present on every type that supports the semantics at any cost, so generic code has one spelling.

The rule is code, not a list: each implementation in the generator's tables carries a cost class (`single`, `short`, `emulated`), and the operators are derived from it.
So `u32 <` (a sign flip on x86) has an operator, `u8 *` (no x86 level and no SIMD128 has an 8-bit multiply) has none, and neither has `i64 *` (no 64-bit multiply on AVX2 or NEON).
**A compare's negation counts as the compare.**
`u64 <=` on AVX2 is `not >`, and `>` is a sign flip and a compare, so the count would be four.
A mask is consumed by a select, a mask combine or a lane test, though, and each absorbs a negation: the select swaps its arms, `and` becomes `andnot`, `any` becomes `not all`.
So the generator classes a negated compare by the compare it negates, and `u64 <=` keeps its operator.
Where a shorter form exists the tables use it instead: unsigned `<=` on x86 is `max(a, b) == b` wherever an unsigned max exists, from SSE2 for 8-bit lanes and SSE4.1 for 16- and 32-bit.

[op-matrix.md](op-matrix.md) is the derived result for every element.
A hand-written list can drift from what the generator emits.

**Scalars broadcast from exactly the element type.**
`v * 2.f` works; `v * 2.0` and `f32x8<K>(1)` do not compile, so a `double` never sneaks in as a silent conversion.

## Results that differ by kernel

- **`mul_add`** fuses where `K::has_native_fma` and rounds twice elsewhere, the scalar kernel included; the last bit is kernel-dependent.
- **A NaN or a ±0 pair in `min`/`max`** is where results differ, and only NEON differs.
  x86, scalar and SIMD128 return `a` on a tie or a NaN, and agree bit for bit; NEON's `vminq`/`vmaxq` propagate the NaN and order -0 below +0.
  Making NEON agree costs a compare and a select for every call, and SIMD hot paths keep NaN out.
- **Out-of-range float-to-int conversion** is unspecified; `convert_saturating` is the spelling that pins it.
- **`rcp_approx` and `rsqrt_approx`** are within a relative 2^-11 of the exact result on every kernel, which is what SSE's 12-bit estimate guarantees.
  NEON's estimate is 8 bits, so it takes one Newton step; SIMD128, and x86 doubles below AVX-512, have no estimate and divide exactly.
  At zero, infinity and below zero the result is unspecified.
- **`convert_saturating`** is the conversion that pins every input: the maximum above the range, the minimum below, zero for NaN.
  NEON and SIMD128 saturate natively; x86 pays two compares and two selects for it.
- **Reductions** use one order on every kernel — lane `i` with lane `i + N/2`, recursively — so they agree bit for bit.
  It is x86's natural order; NEON's pairwise adds cost one extra step per level to match it.

## Moving lanes

`reverse` is generated per kernel: a lane shuffle, or pshufb within each 128-bit block and a block swap above it.
`gather` uses AVX2's gathers for 32- and 64-bit lanes and loads lane by lane everywhere else, since NEON and SIMD128 have none.

`shuffle<I...>()` and `permute(idx)` go through memory on every kernel for now: the vector is stored, its lanes are picked, and the result is loaded.
That is correct and loop-free in effect, and a store-to-load stall slower than a register permute.
The native forms — pshufb and `permutevar` on x86, `tbl` on NEON, `i8x16.swizzle` on SIMD128 — are the follow-up.
They belong in the register tables like every other operation, which is what will put their cost in the [op matrix](op-matrix.md).

## Committed codegen

`tools/gen-simd.py` writes `src/clean-simd/generated/`, on the pattern of typed-geometry's `gen-fixed-int.py`: a uv script, run by hand, with `--check` wired into `dev.py check`.
The kernel tables live beside it in `tools/gen_simd/`, one module per instruction-set family.

## Build floors

`SC_X64_LEVEL` (default `v3`) is what every function may assume, and `SC_WASM_SIMD` (default on) turns on SIMD128.
Its `v2-avx` level, `v2` plus AVX without AVX2, has `v2`'s floor kernel, `sse42`, with `avx2` and `avx512` dispatched above it.
[docs/platforms.md](../../../../docs/platforms.md#x86-64-feature-level-sc_x64_level) has both.
A floor, never a ceiling: compiled at `v4`, a plain AABB loop with no intrinsics in it became AVX-512 scatters.
Anything above the floor is a dispatched kernel.
