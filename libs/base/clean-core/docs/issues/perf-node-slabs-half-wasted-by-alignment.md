---
created: 2026-12-25
priority: someday
refs:
  - file: libs/base/clean-core/src/clean-core/memory/node_allocation.cc
  - file: extern/mimalloc/include/mimalloc/types.h
  - issue: perf-node-allocation-keeps-peak-slabs
---

# Node allocation: slabs of 8 and 16 KiB take twice their size from mimalloc

A slab is aligned to its own size, as a free finds it by masking the pointer: 64 slots of 128 bytes in 8 KiB, of 256 bytes in 16 KiB.
mimalloc aligns blocks of a power of two to their size only up to `MI_PAGE_MAX_START_BLOCK_ALIGN2`, 4 KiB.
Above that `mi_malloc_aligned` asks for size and alignment together, so such a slab takes a block of 16 or 32 KiB and half of it is never used.
Slabs of up to 4 KiB, nodes of up to 64 bytes, waste nothing.

Measured on 2026-12-25 in a large compile on 8 threads that holds 4.2 GB, much of it in maps, with the constant at 16 KiB instead: 0.39 GB less, and no slower.
Left for later: the gain is too low for now, as Philip decided that day.

## The design: refill several slabs at once

`system_refill_slabs_and_allocate_node_bytes` asks for `n` slabs in one block, aligned to one slab, so the alignment is paid once a block:

| slabs a block | 8 KiB slabs | 16 KiB slabs | unused |
|---:|---:|---:|---:|
| 1, today | 16 KiB | 32 KiB | 50% |
| 3 | 32 KiB | 64 KiB | 25% |
| 7 | 64 KiB | 128 KiB | 12.5% |

These follow from mimalloc's size classes and are not measured.
Two slabs in the 16 KiB block one takes today hold only where that block is aligned to 8 KiB, which mimalloc does not promise.

Giving memory back is the work, as slabs go back one at a time and a block only whole, and an exiting thread's slabs are adopted by any other:
- Each slab points to its block, and the block counts its slabs in use, atomically.
  For nodes of 128 and 256 bytes both fit into the slots the metadata blocks already.
- An empty slab whose neighbors are in use goes on a shared list per class, which a refill takes from first.
- Whoever returns the last slab of a block frees it.
  A slab on the shared list belongs to its block, so freeing the block takes its slabs off the list.

The price is that one live node may hold 128 KiB rather than 32.
Only the two large classes need it.

## What else was looked at

- **Patching the constant** in the vendored mimalloc is one line and gave the measurement above, but each update of mimalloc must carry it.
- **A newer mimalloc does not help**: v3.7.3 has the same limit, and by its source starts pages of blocks that are multiples of 4 KiB at offsets of 128 bytes,
  so 4 KiB slabs would take 8 KiB too unless it is built with `MI_PAGE_LARGE_CACHE_OFFSET=0`.
  Check this before updating it; it was read, not measured.
