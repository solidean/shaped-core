---
created: 2026-12-02
tags: [flaky]
refs:
  - file: libs/graphics/shaped-graphics/backends/dx12/tests/dx12-transient-test.cc:80
  - file: libs/graphics/shaped-graphics/backends/dx12/src/shaped-graphics/backends/dx12/dx12_context.create.cc
  - test: sg dx12 - transient buffers and textures asked for in the same order each epoch are made once
  - issue: bug-sg-intel-dx12-device-create-hangs-in-ship-gate
---

# shaped-graphics-dx12-test fails its transient reuse check under one run seed, beside a context whose adapter LUID does not resolve

Under seed 9161295537858971219, `uv run dev.py test shaped-graphics-dx12-test --seed 9161295537858971219` fails, every time it was tried on 2026-12-02 (3 runs).
The same binary passes with another seed, run alone.

What the run reports (measured):

- `c._placed_pool->taken() - taken_before >= 2 * (epochs - 1)` fails as `9 >= 10`, on the hardware backend.
  The test is "sg dx12 - transient buffers and textures asked for in the same order each epoch are made once".
- Beside it, a context creation fails with "no adapter has the LUID ffffffffffffffff (hr=0x887A0002)", `dx12_context.create.cc`; the all-ones LUID looks like one never filled in.
- Tests ran side by side, among them "sg cached PSO - a persisted blob accelerates a later context".

It came in with main as of 2026-12-02, merge `1393632bc`: it fails the same with the one clean-core change on top of that reverted.
Machine: Windows 11, Intel Arc B580, driver 32.0.101.9150, the relwithdebinfo preset.

Hypothesis, unconfirmed: the reuse check counts the placed pool's takes while another test's context shares it, so the order a seed picks decides the count.
The LUID failure may be the same order: a context made to a spec whose adapter was never set.
