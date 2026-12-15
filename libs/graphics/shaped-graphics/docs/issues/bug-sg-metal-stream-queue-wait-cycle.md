---
created: 2026-12-15
refs:
  - file: libs/graphics/shaped-graphics/backends/metal/src/shaped-graphics/backends/metal/metal_transfer.cc
---

# On metal, a stream queued behind an async upload may wait for a stream that waits for it

What is wrong or wanted, and what is already known.

Found by reading, not reproduced.

A stream orders behind a pending async transfer by a wait on the streaming queue (`metal_transfer_system::order_stream_copy`), and a queue wait holds back everything committed after it.
An async transfer in turn waits on the transfer queue for a stream still filling its resource (`wait_for_queues`).
The comment in `order_stream_copy` says an async transfer never queues behind a stream, which `wait_for_queues` contradicts.

The sequence that should close a cycle:

- stream J fills buffer A over several batches;
- an async upload to A waits for J, and holds back every later upload on the transfer queue;
- an async upload to B is committed behind it;
- stream K on B waits for that upload, and a batch of K's is committed before J's last one;
- J's remaining batches wait behind K's, which waits for an upload that waits for J.

A fix may hold K back in the actor, as a job waiting for a direct-queue submission already is, rather than on the queue.
A test of this sequence comes first; a cycle shows as a 4 s standstill, as in `sg metal - an upload racing a submission on one buffer never waits for the list that waits for it`.
