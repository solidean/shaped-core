---
created: 2026-12-04
refs:
  - file: libs/base/nexus/docs/external-runner.md
  - file: libs/base/clean-core/src/clean-core/platform/file_access.hh
closed: 2026-12-04
resolution: fixed
---

# The runner report says, per test, whether the test used a GPU

A tool that runs test binaries in the background, such as a build server rerunning tests after an edit, must be able to leave GPU work out.
A test hung in a GPU driver can time out the GPU's engines again and again, reset the driver, and take down other processes' devices with it.
Many binaries hold CPU tests and GPU tests side by side, so the tool needs the answer per test, not per binary.

## Why not a cheaper signal

* **Linking a graphics library is no signal**: a binary may link shaped-graphics for one type and never open a device.
* **Naming `d3d12.dll` or `vulkan-1.dll` in the image** has the same flaw, and says nothing per test.
* **Device creation alone misattributes**: suites share one device, made once in a function-local static by whichever test comes first,
  so only that test, or every test as unattributed setup, would be blamed.

## Wanted

* **A clean-core hook for GPU use**, beside `cc::file_access::note_read`: a call that says "GPU work happened now", with the backend and the adapter.
  It costs nothing when nobody listens, like the file-access notes.
* **shaped-graphics calls it** on each submission to a queue and on each device it creates, in every backend.
* **nexus attributes it to the running test** as it attributes file reads, and the runner report gains a per-test field, say `gpu`: the backends and adapters used.
  Use no test can be blamed for counts for every test, as unattributed reads do.
* external-runner.md documents the field, and its format version changes with it.

## Done when

A binary with CPU and GPU tests writes a runner report in which exactly its GPU tests carry the field, its shared device notwithstanding.
