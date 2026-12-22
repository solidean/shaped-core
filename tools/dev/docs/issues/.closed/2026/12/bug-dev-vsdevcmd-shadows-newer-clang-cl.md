---
created: 2026-12-01
tags: [dev.py, windows, toolchain]
refs:
  - file: tools/dev/lib/core/visual_studio.py
  - file: tools/dev/lib/toolchain/toolset.py
  - file: tools/dev/cmd/check.py
  - file: tools/dev/cmd/args.py
  - file: tools/cmake/ConfigureEnvironment.cmake
  - file: libs/base/typed-geometry/tests/scalar/fixed_int-test.cc
  - file: libs/base/typed-geometry/tests/benchmarks/fixed_int-benchmark.cc
closed: 2026-12-02
resolution: fixed
---

# dev.py on Windows builds with the Build Tools' old clang-cl ahead of a newer LLVM, and `check` has no `--toolset` to escape it

Since 0c30529ec ("dev: find Visual Studio Build Tools"), dev.py finds the Visual Studio Build Tools' VsDevCmd and enters it.
The PATH VsDevCmd hands back puts the Build Tools' own clang-cl, from their "C++ Clang tools" component, ahead of `C:\Program Files\LLVM\bin`.
On a machine with both installed, the default clang preset therefore builds with the older clang-cl, which crashes on typed-geometry.

## Seen (2026-12-01, Windows 11, VS 2022 Build Tools and LLVM 23.1.3)

The two compilers:

```text
> "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Tools\Llvm\x64\bin\clang-cl.exe" --version
clang version 19.1.5
Target: x86_64-pc-windows-msvc

> "C:\Program Files\LLVM\bin\clang-cl.exe" --version
clang version 23.1.3 (https://github.com/llvm/llvm-project 0d261d1ca552c95a8f007e061c787ac7132fbcbc)
Target: x86_64-pc-windows-msvc
```

Inside VsDevCmd, `where clang-cl` lists the Build Tools' one first, then LLVM's.

1. **An existing build directory is refused.**
   It was configured before 0c30529ec, when dev.py found no VsDevCmd, so `ConfigureEnvironment.cmake` recorded it as configured outside the developer environment.
   The next `dev.py` configure runs inside one and fails with "This build directory was configured outside the developer environment, and is now being configured inside the developer environment".
   `dev.py clean` gets past it, as that message intends; the refusal itself is right, but the update gives no warning that every Windows build directory needs it.
2. **After a fresh configure, clang-cl 19.1.5 crashes compiling `tests/scalar/fixed_int-test.cc` and `tests/benchmarks/fixed_int-benchmark.cc`, every time.**
   The test's compile line, run by hand inside VsDevCmd with the Build Tools' clang-cl:

   ```text
   clang-cl /nologo -TP -DNX_BENCH_HAS_HW_COUNTERS=1 -I...\typed-geometry\src -I...\clean-core\src -I...\clean-core\generated\RelWithDebInfo
     -I...\nexus\src /DWIN32 /D_WINDOWS /EHsc /O2 /Ob1 /DNDEBUG -clang:-std=c++23 -MD -Zi /Oy- /clang:-march=x86-64-v3
     /clang:-ffp-contract=off /Ob2 /Fo...\fixed_int-test.obj -c -- ...\typed-geometry\tests\scalar\fixed_int-test.cc
   ```

   ```text
   PLEASE submit a bug report to https://github.com/llvm/llvm-project/issues/ and include the crash backtrace, preprocessed source, and associated run script.
   Stack dump:
   1.  <eof> parser at end of file
   2.  Per-file LLVM IR generation
   3.  ...\tests\scalar\fixed_int-test.cc:637:6: Generating code for declaration '(anonymous namespace)::check_same_width_against_bitint'
   4.  ...\tests\scalar\fixed_int-test.cc:642:5: LLVM IR generation of compound statement ('{}')
   Exception Code: 0xC0000005
   ```

   `check_same_width_against_bitint` compares `fixed_integer` against `_BitInt`, whose code generation clang 19 crashes on; clang-cl 23.1.3 compiles the same line.
3. **`dev.py test --toolset "C:/Program Files/LLVM/bin/clang-cl.exe"` works around it**, in a build directory of its own.
   **`dev.py check` has no `--toolset`**, so `dev.py check --fix`'s test step builds the default preset with the Build Tools' clang-cl and cannot get past the crash.
   The pre-push gate cannot pass on such a machine.

## Expected

- dev.py builds with the newest clang-cl installed, or the one the project requires, rather than whichever VsDevCmd puts first.
  Keeping `C:\Program Files\LLVM\bin` ahead of the Build Tools' `VC\Tools\Llvm` after entering VsDevCmd would do it, as before 0c30529ec when LLVM's clang-cl was the one on PATH.
- When the clang-cl it finds is older than the project's floor, dev.py refuses with a message naming the compiler, its version and the floor, before configuring.
  [requirements.md](../../../../../../../docs/requirements.md) names no Windows floor.
  The CI job pins LLVM 22.1.8, since its MSVC 14.52 STL refuses anything below Clang 22 (`STL1000`), per [ci.md](../../../../../../../docs/guides/ci.md).
- `dev.py check` accepts `--toolset` like `dev.py test`, and passes it to its test step.
