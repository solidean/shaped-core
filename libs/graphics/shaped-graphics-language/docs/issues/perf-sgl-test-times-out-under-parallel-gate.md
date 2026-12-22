---
created: 2026-12-02
refs:
  - test: shaped-graphics-language-test
---

# shaped-graphics-language-test passes its timeout beside seven other test binaries in a ship gate

Measured once, on 2026-12-02, Windows, `relwithdebinfo-clang`, in a `dev.py ship` gate.
The build server ran eight test binaries side by side at `--jobs 2` each, and shaped-graphics-language-test passed its timeout with 1586 tests unfinished.
shaped-shader-library-test did the same with 307, so the cause looks like the gate's load rather than one test.
Both passed on the rerun, at `--jobs 4`; alone, the SGL binary takes about 30 s.

The tests still running at the cut were the slowest compiles: "sgl ir - with no feature granted and the 6.6 fills, every dx12 entry of the repo's SGL stays at Shader Model 6.6",
"sgl autodiff - random programs: forward agrees with backward, and both with central differences", and slib's "sgl signature - DXIL's packer places every element of the repo's SGL as DXC does".
perf-slib-test-over-default-timeout-on-debug has slib's side of it.
