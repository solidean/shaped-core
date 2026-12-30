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

Seen again 2026-12-24, on an idle machine, dx12 on an RTX 5070 Ti, by a smaller scene:
`sv::render_settled` in `render_mode::raster` of a gray `openpbr` floor quad and a white `unlit` quad above it, under one directional light, from straight above.

- **Measured, from the run's recording**: 103,914 `sv.raster` frames in 119 s, and the image still at 0 of 16 samples; the process used 5% of the CPU.
- The image handed back is one gray throughout, 120 of 255 where the unlit quad should be white, so at least that quad draws as the stand-in.
- It failed in 5 runs and passed in 4, those with `--rec` or with a wavefront or a hybrid capture before it among them; what decides it is open.
- **So a loaded machine is not needed**, and the raster capture itself is what never finishes.
- **Hypothesis, not checked**: `raster_layer` keeps `samples` at 0 while a stand-in is pending, and one permutation's stage in `raster_routine` stays pending for good.

Seen again 2026-12-27, dx12 on an RTX 5070 Ti, relwithdebinfo, by `sv - a denoised capture is smoother than the raw one` and the quadric raster test:

- **Measured**: each run alone on an idle machine with `--repeat 2`, both failed within the two runs, at the 110 s limit.
- In a full run of the suite, `sv - the wavefront traces the megakernel's quadrics and decals` stopped progressing too, until the watchdog ended the binary; alone it passed 4 of 4.
