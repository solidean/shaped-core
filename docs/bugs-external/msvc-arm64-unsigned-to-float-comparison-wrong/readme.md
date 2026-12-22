# MSVC 14.44 arm64 /O2 converts a uint of 2^31 and above to float as signed

**Status:** fixed upstream in toolset 14.52, not filed; CI's arm64 job builds with 14.52.
**Affects:** `cl` 19.44 (toolset 14.44.35207) targeting arm64 at `/O2 /Ob2`.
Not `/Od`, not toolset 14.52.37025, not x64 on any of 14.29, 14.44 or 14.52.
**Found by:** `libs/graphics/shaped-graphics-language/tests/emit/int-compare-emit-test.cc`, whose `check_int_slice` failed on the upper eight uint slices on CI's `windows-11-arm` runner alone.

## What happens

The test compares `float(x) op c` against the same comparison decided on the integer, for a stride through every `uint32_t`.
Under `/O2` on arm64, a `uint32_t` of 2^31 or more converts to the float of the same bits read as `int32_t`:
2147483648 becomes -2147483648.0 (bits `0xcf000000`), so the float comparison disagrees with the integer one.

```
cl 14.52.37025 arm64  O2   ok            not reproduced: 0 of 16 slices disagree
cl 14.52.37025 arm64  Od   ok            not reproduced: 0 of 16 slices disagree
cl 14.44.35207 arm64  O2   MISCOMPILED   REPRODUCED: 8 of 16 slices disagree
cl 14.44.35207 arm64  Od   ok            not reproduced: 0 of 16 slices disagree
cl 14.52.37025 x64    O2   ok            not reproduced: 0 of 16 slices disagree
cl 14.44.35207 x64    O2   ok            not reproduced: 0 of 16 slices disagree
cl 14.29.30133 x64    O2   ok            not reproduced: 0 of 16 slices disagree
```

Exactly the slices whose integers have the top bit set disagree, which is the tell of a signed conversion (`scvtf`) where an unsigned one (`ucvtf`) belongs.
Toolset 14.29 is installed on the arm64 image for x64 alone, so it has no arm64 row.

## Why it is the compiler and not us

Converting a `uint32_t` to `float` yields a nonnegative value for every input, by the language's rules; no source can make 2147483648u convert to a negative float.
The same source is correct at `/Od` on the same compiler, on the next toolset, and on x64 with all three toolsets.

The repro keeps the shape of the original, since the bug needs it:
the bound computation is `noinline`, as it lies in another library in the original,
and each slice is its own `noinline` function reached through a `volatile` table, as a test runner reaches its tests, so each gets its own inlined copy of the loop.

## Reproducing

```bash
uv run run.py   # every toolset installed here, at /O2 and /Od, for the host's architecture
```

Exit code 1 means it reproduced, 0 means it did not.
The script finds Visual Studio through `vswhere` and needs nothing else; there is no shaped-core dependency and no `dev.py`.
It needs an arm64 Windows host to reproduce.

## What we do about it

Nothing in the tree: [ci-windows-arm-msvc.yml](../../../.github/workflows/ci-windows-arm-msvc.yml) pins toolset 14.52, which compiles it correctly.
The exposure is a consumer building shaped-core with `cl` 14.44 for arm64 at `/O2`, where any `uint32_t` to `float` conversion of a value of 2^31 or more may come out negative.

## Re-checking

Nothing to re-check for a fix, which 14.52 has.
If CI goes back to VS 2022's toolset for arm64, run `run.py` on the runner first.
