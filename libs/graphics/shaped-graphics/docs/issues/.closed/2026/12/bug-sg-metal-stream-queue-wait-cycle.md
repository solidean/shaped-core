---
created: 2026-12-15
refs:
  - file: libs/graphics/shaped-graphics/backends/metal/src/shaped-graphics/backends/metal/metal_transfer.cc
closed: 2026-12-15
resolution: fixed
---

# On metal, a stream queued behind an async upload may wait for a stream that waits for it

What is wrong or wanted, and what is already known.

Found by reading, then reproduced in 3 of 3 runs by the test named at the end.

A stream orders behind a pending async transfer by a wait on the streaming queue (`metal_transfer_system::order_stream_copy`), and a queue wait holds back everything committed after it.
An async transfer in turn waits on the transfer queue for a stream still filling its resource (`wait_for_queues`).
The comment in `order_stream_copy` says an async transfer never queues behind a stream, which `wait_for_queues` contradicts.

The sequence that should close a cycle:

- stream J fills buffer A over several batches;
- an async upload to A waits for J, and holds back every later upload on the transfer queue;
- an async upload to B is committed behind it;
- stream K on B waits for that upload, and a batch of K's is committed before J's last one;
- J's remaining batches wait behind K's, which waits for an upload that waits for J.

It needs no second batch of J's: a stream to an unrelated buffer already stood still for 4 s behind K's wait.
The GPU's watchdog then broke the tie in the wrong order, and buffer A held J's bytes instead of the upload's, with no error.

The actor now holds K back until the upload has landed, as it does a job waiting for a direct-queue submission, and the streaming queue waits on nothing.
The test is `sg stream - a stream behind an async upload that a stalled stream holds back parks no other stream`.
