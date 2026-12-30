---
created: 2026-12-30
refs:
  - test: "sg - a tlas takes instances a compute pass wrote after the host's, held or borrowed alike"
  - file: libs/graphics/shaped-graphics/tests/pipeline/partitioned-tlas-test.cc
---

# WARP 1.0.21 faults in an acceleration-structure build now and then, on CI's Windows Clang job

`shaped-graphics-test` failed on CI's Windows Clang job in 4 of its last 10 runs on `main` (December 2026), each time inside the pinned WARP 1.0.21:

- Runs 52699026857 (Dec 30) and 52559640377 (Dec 29): every ray of the GPU-written TLAS test misses, the host's own instance included, so the trace read nothing at all.
  The WARP device is removed within the next 100 ms ("plug-and-play stop"), and every test after it fails on the lost device.
  The first trace failed on Dec 29 ("held"), the second on Dec 30 ("borrowed").
- Runs 52099734706 and 52121018000 (Dec 27): an access violation, the first symbolized inside WARP's BVH builder:
  `memcpy` under `WARPMemoryDescription::RetrieveImpl` under `DXR::BuildBVH::Task_ComputeAABBs`, on WARP's thread pool.
  The tests in flight then were a compacted BLAS's refit and the differential corpus, not the GPU-written TLAS.

Measured locally (AMD RX 9070 XT machine, relwithdebinfo-clang), the same fault inside WARP 1.0.21's own frames once, in the GPU-written TLAS test, on the first run after the DLL was staged anew.
It did not come back in about 400 further runs of that test, on WARP alone or beside the hardware adapter, warm or under `SC_SG_COLD=all`.

Ruled out: an inactive instance alone.
[warp-tlas-null-blas-instance-crashes](../../../../../docs/bugs-external/warp-tlas-null-blas-instance-crashes/readme.md) builds one standalone, and 1.0.21 takes it in 50 of 50 runs, and with four devices at once.
Windows' own WARP faults on it every time, which is that entry's known issue.

Open hypotheses, none tested:

- A BLAS or an instance buffer released while a build on WARP still reads it, which hardware survives because the address stays mapped.
  `Task_ComputeAABBs` reading through a memory description fits that.
- A difference between sg's instance records and the repro's that 1.0.21 cares about: GPU-written records, a scaled transform, the debug layer.

Reproduce, once it is found again: `SC_DX12_ADAPTER=warp SC_SG_COLD=all uv run dev.py test shaped-graphics-test --repeat 20 --timeout 180`, which emulates the CI job.
