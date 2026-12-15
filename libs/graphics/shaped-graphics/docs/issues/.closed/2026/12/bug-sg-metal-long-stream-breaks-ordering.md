---
created: 2026-12-15
refs:
  - file: libs/graphics/shaped-graphics/backends/metal/src/shaped-graphics/backends/metal/metal_transfer.cc
closed: 2026-12-15
resolution: fixed
---

# On metal, work waiting over 4 s for a stream runs before it

What is wrong or wanted, and what is already known.

An async transfer or a command list that touches a resource a stream is still filling waits for the whole stream by a wait on its Metal queue.
Metal's watchdog ends such a wait after about 4 s, deadlock or not, and the waiting work then runs before the stream.

## Measured

A stream from a source that held its bytes back, an async upload to the same buffer right behind it, then a readback, on an M5 Max with macOS 27.2:

- held back for 3 s, the buffer held the upload's bytes, as it must;
- held back for 6 s, it held the stream's, with no error reported and the device not lost.

A command list in the upload's place read right bytes after 3 s; after 6 s it had already run, and copied zeros, again without an error.

## Resolution

Nothing waits for a stream on a Metal queue anymore.
The direct queue's work is held on the host, in order, while its head waits for a stream, and an async transfer behind one runs as a job of the stream actor.
The Metal backend's readme has the rules; `sg stream - work behind a stalled stream runs after it, however long it stalls` covers the 6 s under `--thorough`.

Found on the way: a stream cancelled while queued behind another signaled its place at once, which let go whatever waited for the one before it.
