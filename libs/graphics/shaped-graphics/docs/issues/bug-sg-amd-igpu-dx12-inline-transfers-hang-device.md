---
created: 2026-12-03
refs:
  - test: "sg - one epoch's inline transfers may exceed the ring"
  - test: sg - an inline upload larger than the ring is staged anyway
---

# AMD's integrated GPU hangs on dx12 during the inline-transfer tests, under the whole binary's load

Measured on 2026-12-03 on `AMD Radeon(TM) Graphics` (Ryzen integrated), driver 2026.04.17, `relwithdebinfo-clang`.
`SC_GPU="Radeon(TM) Graphics" uv run dev.py test shaped-graphics-test` hung in 1 of 5 runs at the commit before this issue, and in 3 of 4 with that day's vulkan transfer changes.
Those changes pick the same transfer family on this device, so the rate difference is taken as noise, not cause; unconfirmed.
Within seconds the dx12 debug layer reports `DXGI_ERROR_DEVICE_HUNG`, from the `sg-dx12-upload-async` thread, and the nexus watchdog ends the run 90 s later.
Every hang had the inline-transfer tests in flight: these two, and once "sg - an init_once failing after a reload is the old generation's verdict, not the new one's".
Run alone, each passes; the hang needs the whole binary's concurrent load.
No `Kernel_141` report was written, so Windows recorded no TDR for it.

Not reduced yet.
Next: repeat the inline-transfer tests together under `--repeat`, then with the dx12 debug layer off, to tell a driver hang from sg work that never completes.
