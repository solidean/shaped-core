---
created: 2026-12-21
refs:
  - file: libs/graphics/shaped-viewer/tests/quadric-raster-test.cc
  - test: "sv - a quadric draws on the raster path where the tracer draws it, and from inside its box"
  - test: sv - a denoised capture is smoother than the raw one
  - test: "sv - an orthographic camera draws a quad the same size at any distance, traced and raster alike"
---

# A capture's accumulation never progresses on a loaded machine: the loop spins raster frames and the test hits its time limit

Seen 2026-12-21 on a Windows machine whose CPU was 80% busy with other work, dx12 on an RTX 5070 Ti, relwithdebinfo:
three dx12 hardware tests failed in `dev.py ship`, and the quadric one again when run alone.

- **Measured, from the run's recording**: in 111 s the quadric test drew 92,956 `sv.raster` frames and `sv.pathtrace` ran 9 times;
  its first capture, the megakernel reference at 16 samples, never completed, and `REQUIRE(... < 110.0)` ended it.
  The GPU was idle meanwhile.
  Another test logged "settled render: giving up after 120 s at 0/4 samples per pixel".
- **Not slowness**: no sample count makes a capture that never accumulates finish; trimming the tests does not help.
- **Hypothesis, not checked**: each test's loop sets the camera and the scene again every frame,
  and something of that restarts the accumulation when frames come at another pace than on an idle machine.
- The orthographic-camera test passed when run alone.
