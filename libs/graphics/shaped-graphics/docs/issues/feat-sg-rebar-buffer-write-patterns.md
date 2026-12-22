---
created: 2026-12-10
refs:
  - file: libs/graphics/shaped-graphics/src/shaped-graphics/resource/rebar_buffer.hh
  - symbol: rebar_buffer
---

# A rebar buffer offers only one span write, and says nothing of a slow pattern

`rebar_buffer<T>::write(offset, span)` is the whole CPU surface on purpose: one memcpy is the pattern write-combined memory rewards.
Other patterns may earn a place once a caller needs them:

- A write-only element proxy, `rb[i] = v`, under which `rb[i] += v`, `rb[i].field = x` and reading `rb[i]` do not compile, since each hides a read.
- A forward-only cursor, `rb.writer().push(v)`, sequential by construction, for data built in place rather than assembled first.
- A raw write-only pointer, for streaming stores or a third-party writer.

Nothing warns about a slow pattern yet either.
What is known to be slow (AMD's and NVIDIA's guidance, MJP's measurements):

- Many small writes scattered over the buffer: each pays a bus transaction, and strides over 128 bytes can run 2x slower than writes to a system-memory upload heap.
- Writes that are not whole, aligned 64-byte lines, which leave write-combining buffers partially filled.

tests/buffer/rebar_buffer-benchmark.cc measures them, on an RTX 5070 Laptop GPU at Gen4 x8 with the GPU busy:
a whole 64 MiB write runs at 10.9 GB/s, and 16 bytes every 256 at 1.7 GB/s of bytes written, against 19 GB/s into system memory.
An idle laptop GPU parks its link at Gen1, where a whole write falls to 1.4 GB/s; a game keeps it busy, a loading screen may not.

A debug-build counter of writes per buffer per epoch, warning past a threshold of small writes, is one shape; measure what a threshold should be first.

Also open on dx12: PIX may move a GPU upload heap to system memory unless the heap carries `D3D12_HEAP_FLAG_TOOLS_USE_MANUAL_WRITE_TRACKING`,
and each write is reported with `TrackWrite` before `ExecuteCommandLists`.
