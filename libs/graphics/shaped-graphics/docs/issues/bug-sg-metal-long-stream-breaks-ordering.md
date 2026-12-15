---
created: 2026-12-15
refs:
  - file: libs/graphics/shaped-graphics/backends/metal/src/shaped-graphics/backends/metal/metal_transfer.cc
---

# On metal, work waiting over 4 s for a stream runs before it

What is wrong or wanted, and what is already known.

An async transfer or a command list that touches a resource a stream is still filling waits for the whole stream by a wait on its Metal queue.
Metal's watchdog ends such a wait after about 4 s, deadlock or not, and the waiting work then runs before the stream.

## Measured

A stream from a source that held its bytes back, an async upload to the same buffer right behind it, then a readback, on an M5 Max with macOS 27.2:

- held back for 3 s, the buffer held the upload's bytes, as it must;
- held back for 6 s, it held the stream's, with no error reported and the device not lost.

Not measured: a command list in the upload's place.
One that waited out the watchdog in a deadlock was reported as `MTL4CommandQueueErrorTimeout` where it was long, which loses the device.

## Directions

- Hold the waiting work back on the host until the stream has ended, as the stream actor does its own jobs.
  An async transfer can be held so; a command list cannot without holding every later submission too.
- Or state a limit in the streaming contract, and report a wait that ran into the watchdog as an error.
