# Concept: async upload

## What async upload is

**Async upload** streams CPU→GPU buffer writes on a **dedicated transfer (copy) queue**, off the frame path.
`ctx.upload.bytes_to_buffer` hands the source bytes to a background [`cc::threaded_actor`](threading.md) and returns immediately.
The bytes are held alive by a [`cc::pinned_data`](../../../../base/clean-core/src/clean-core/container/pinned_data.hh).
The actor memcpys them into a persistently-mapped staging buffer and records a copy on the transfer queue.
It is the context-level mirror of the inline [`cmd.upload`](upload.inline.md).
`cmd.upload` records into a command list and is visible to later commands in it; `ctx.upload` is decoupled from any list or epoch.

It is the right tool for **bulk asset streaming** — large, not-needed-this-instant writes that must not stall the recording thread or burn main-queue time.
For small, must-be-visible-now per-frame writes, use [inline upload](upload.inline.md).

**Fire-and-forget.** The call returns `void`.
The source bytes are only read during the memcpy into staging, so the caller may free the original immediately — the pin keeps them alive until the copy consumes them.
Inline upload copies synchronously instead.
Empty data is a no-op.

**A buffer that starts filled is created in one call.**
`ctx.persistent.create_buffer_from_data`, `create_buffer_from_pod` and `create_buffer_from_bytes` allocate a buffer sized to the data and fill it through this path.
They are the preferred spelling over `create_buffer` followed by an upload, since no command list is needed and the automatic sync below makes the buffer readable at once.

**Only a persistent resource can be the target.**
The copy runs on the transfer queue, and nothing orders it against the epoch boundary that recycles a transient resource's storage.
`ctx.upload`, `ctx.download` and `ctx.stream` assert on a transient target; a transient resource transfers inline instead.

## Why sync is automatic in both directions

The staged copy runs **later**, asynchronously, on a queue the caller never sees.
For the CPU timeline `submit → async upload → submit` to just work — no future to poll, no manual barrier — the system needs sync in **both directions**.
Each direction is a **cross-queue GPU wait**, never a CPU stall, and both ride on two per-resource stamps reserved synchronously at the record call.
Metal's GPU ends such a wait after about 4 s, so there a copy behind an unfinished list runs on the direct queue instead, right behind that list.

**Forward — a later reader waits on the copy.** A command list that reads the buffer after the upload must not execute until the copy has run, or it reads stale bytes.

- The upload reserves a **completion value** on a monotonic counter and **stamps it onto the buffer** (atomic max) before the actor runs.
  Any list submitted afterwards therefore sees a value to wait on, whenever it recorded its read.
- At submit, every buffer the list touched folds its completion value into the list's required waits.
  Touching covers uploads, downloads, buffer copies, and a buffer bound into a binding group.
- At **submit**, the main queue is told to **wait on each resource's completion timeline** for the value it owes, before executing the list.
  One wait per distinct timeline the list touches — see the completion section below for why they cannot collapse into one.

**Reverse — the copy waits on an earlier user.**
A command list submitted *before* the upload that uses the buffer must finish before the copy overwrites it, or the copy races an in-flight reader or writer.

- Each command list, at submit, **stamps every buffer it used with its submission token** (atomic max).
- The upload reads that token when recorded and carries it.
  When the actor submits the window holding the copy, it first makes the **transfer queue wait on the main queue's submission fence** for that token.
  One wait per window covers every buffer copied in it.

**Reverse — the copy also waits on a pending readback.**
An async or streaming *download* of the same resource runs on the download's own transfer queue, so the submission-fence wait does not cover it.
The upload reads the resource's pending download values, async and streaming, when recorded, and the window holding the copy **waits on that resource's download timeline** before executing.
A job with that wait still pending keeps the strict scheduling rules below.

Both waits point strictly **backward in the CPU submission order**, so *per operation* the dependency graph is acyclic — no deadlock — and the timeline is easy to reason about.
Multiple async uploads to the **same** buffer compose correctly.
They are processed in order, their copies stay in order on the transfer queue, and each waits on a token at least as high as the previous, so the last upload wins.
That is an *ordering family* rather than a global order: jobs sharing a destination keep their submission order, and jobs that do not are free to overtake each other.
So an upload blocked behind a slow command list is filled around instead of stalling every later copy behind it.

**Scheduling rules keep that acyclic at the window level.**
The reverse wait is issued once per *window*, on the max token over its copies, hoisted ahead of the window's execute.
So a window must never *both* signal a completion `V` *and* carry a reverse wait that transitively depends on `V`.
The hoisted wait would then sit ahead of the very copy whose signal it needs, closing a cycle.

**A list waits only on upload values reserved before it was submitted**: it folds them in before it takes its token.
So each job records the last token submitted when its value was reserved, `reserved_after`, read after its own wait token and so never below it,
and a window may wait on a still-pending token **no higher than the lowest `reserved_after` of the jobs it holds**.
A job joins only while that stays true with its own token and `reserved_after` counted in.
A burst of uploads made after the lists they wait on therefore shares windows, however long those lists run.

A pending **readback** wait has no such order to lean on, so a job owing one keeps two strict rules:

- it **may not join a window that has already finished an upload**;
- once it *is* in the open window, **no other job may join it**, so no other job's completion can land beside its wait.

**A third keeps it acyclic across windows: a job's wait token, its sequence and its completion value are taken in that order, as one step against every other upload.**
The scheduler takes async jobs in sequence order, so a job whose token names a list comes after every job that list waits on, whichever thread enqueued them.
Sequenced in the order jobs reached the actor instead, a job enqueued from another thread could overtake one a list already waits on,
its window's wait then sitting on the copy queue ahead of the very copy the list needs: each queue waiting on the other, a GPU stuck for good.

Both hold **independent of the order jobs are packed in**: the bound counts every job a window holds, whichever was packed first,
and a job owing a readback has its window to itself.

Over-waiting on a higher (monotonic) value is always safe, and neither stamp is ever reset — a stale value only ever yields a cheap already-satisfied wait.
A command list's access tracking reads these stamps at submit, which is how it orders itself against the transfers of the resources it touches — see [barriers](barriers.md).

The **happens-before rule** the caller relies on: an upload is ordered against command lists whose *submit* happens before it (reverse) or after it (forward), on the same thread.
A buffer concurrently used by a list recording in parallel with the upload is a hazard the caller must avoid — v1 is persistent-buffer, single-writer.

## Why staging is triple-buffered (pipelining)

The staging buffer is split into a small number of fixed-size **windows** — **three**.
Only the actor thread fills them, so there is no concurrent-recording hazard and no per-epoch reclaim bookkeeping.
What remains is a per-window **staging fence** the transfer queue signals as each window's copy completes.
A window's size is a backend config knob, and can also be changed at runtime — see the resize note in the dx12 section below.

The count of three windows is what lets **CPU memcpy and GPU copy overlap**:

- The actor fills the current window and **submits it as soon as it fills** — or as soon as the inbox drains, for low latency — then rolls to the next window.
- It reuses a window's memory only **three submissions later**, so on coming back to a window that window's copy is almost always already done and the reuse wait is free.
  At any instant one window is being copied by the GPU, one was just submitted, and one is being filled by the CPU.

With fewer windows the actor would stall on the window it just handed the GPU, a sync bubble; more only adds staging memory.
An upload **larger than one window** simply **packs across successive windows**.
Each window copies its slice, and the window holding the upload's last byte is the one whose completion satisfies the reader wait.

Two kinds of fence on the transfer queue, both signaled per window:
- the **staging fence** — one per system, signaled every window, gating window reuse and thus reclaim;
- a **completion timeline per destination resource** — signaled up to the *highest value that resource finished* in the window, and what the main queue waits on.
  A window carrying only mid-upload chunks finishes nothing and signals nothing.

**Completion is per resource, not per system**, and that follows directly from out-of-order selection.
"Signal the highest value I finished" is only exact where completion order matches reservation order.
That is guaranteed inside a family and deliberately broken across families, so an upload can overtake an unrelated blocked one.
One shared counter therefore reports a low-numbered upload complete the moment any higher-numbered one finishes.
A reader then stops waiting for a copy that has not run.
So the **timeline is the family**: [`dx12_completion_group`](../../backends/dx12/src/shaped-graphics/backends/dx12/dx12_completion_group.hh), one per resource per direction.
Groups come from a pool and are recycled when the resource dies, so the fence count tracks the copyable resources alive rather than every resource ever made.
A value is meaningless without the timeline it was reserved on, so every stamp and every wait carries both.

Finished upload jobs, and their pins, are destroyed on the actor thread.
That is off the submission path, so releasing a large pin never stalls a latency-sensitive thread.

## Invariants

Preserve these; the rest is tuning:

1. **Sync is automatic in both directions.**
   Forward: a later command list that reads the buffer waits on the copy — completion value stamped before enqueue, main queue waits at submit.
   Reverse: the copy waits on the last command list that used the buffer — submission token stamped at submit, transfer queue waits before the copy.
   No future, no manual barrier; waits point backward in submission order, so the graph is acyclic.
2. **The source pin outlives the memcpy into staging**, and the job is then destroyed on the actor thread — the caller may free its bytes as soon as the call returns.
3. **Triple-buffered windows keep CPU and GPU overlapped** — a window is reused only after enough others have been submitted that its copy is, almost always, already done.
4. **A completion value only means anything on its own timeline.**
   Out-of-order selection is exactly what makes a shared one wrong, so the two must change together.
   Any future scheduling that lets jobs overtake *within* a family has to split the timeline the same way.

## Current simplifications (deferred)

Not invariants — v1 shortcuts:

- **Persistent buffers only**, and **single-writer**: an async upload to a buffer concurrently used by an in-flight list is the caller's hazard to avoid.
- **Coarser than per-buffer state**: the stamps are single monotonic values per buffer, a down-payment on the per-resource state-tracking layer landing separately, which should replace them.
- **No CPU-observable completion** — no `upload_token`, no future.
  Completion is expressed purely as the automatic GPU wait; a cheap poll on the resource's timeline could be exposed later if a "safe to reference now" signal is wanted.
- **A future streaming system** can claim the unused tail of a partially-filled window instead of submitting it early, which v1 does not need.

## dx12 implementation

- [`dx12_upload_async.hh`](../../backends/dx12/src/shaped-graphics/backends/dx12/dx12_upload_async.hh)
  / [`.cc`](../../backends/dx12/src/shaped-graphics/backends/dx12/dx12_upload_async.cc)
  — the copy actor, the three-window packing, and the two fences.
  The transfer queue is the system's **own** `D3D12_COMMAND_LIST_TYPE_COPY` `ID3D12CommandQueue` (`_copy_queue`).
  It is separate from the download system's, so their windows never FIFO-block each other — see [async download](download.async.md).
  The staging buffer is a persistently-mapped `D3D12_HEAP_TYPE_UPLOAD` committed buffer of `window_bytes * 3`, and the copy is `ID3D12GraphicsCommandList::CopyBufferRegion`.
  The **staging fence** is the system's own `_window_fence`; completion rides the per-resource timelines above, so the system owns no completion fence of its own.
- The **copy queue** is created in the system's `initialize`, alongside the staging buffer.
  The completion timelines come from the context's `dx12_completion_group_pool`, brought up before any resource can be created.
  They are torn down — actor drained, copy queue idled — in the system's `shutdown`.
  That is called from [`dx12_context.cc`](../../backends/dx12/src/shaped-graphics/backends/dx12/dx12_context.cc) `shutdown`.
  The system owns one `ID3D12GraphicsCommandList` (reused across windows) plus one `ID3D12CommandAllocator` per window slot, cycled on the window fence.
  Deliberately **not** the shared epoch-gated `dx12_command_allocator_pool`, which is for resources that observe epoch semantics.
- The per-resource stamps live on `dx12_buffer`: `_pending_async_upload_value` (forward) and `_last_used_submission_token` (reverse), plus the `_upload_group` the forward value is counted on.
  `track_buffer_access` in [`dx12_command_list.cc`](../../backends/dx12/src/shaped-graphics/backends/dx12/dx12_command_list.cc) records the buffer in the list's touched set.
  At submit, `fold_transfer_waits` folds each touched buffer's forward value into `_required_copy_waits`.
  That is a list rather than one value, since waits on different timelines cannot be merged into a single maximum.
  Submit then stamps the reverse one with the list's token.
  The forward wait is one `_queue->Wait(group->fence, value)` per distinct timeline at command-list submit.
  The reverse wait is `_copy_queue->Wait(_submission_fence, ...)`, issued before a window's copies.
  `candidate_for` in [`dx12_upload_async.cc`](../../backends/dx12/src/shaped-graphics/backends/dx12/dx12_upload_async.cc) enforces the window-level acyclicity rule,
  against the open window's highest pending token and lowest `reserved_after`, which `note_joined` keeps.
  So a window never both signals a completion and waits on a token that depends on it.
- **Async texture copies assume the texture is already in the COMMON layout** — the copy queue can't run layout barriers.
  A freshly-created texture qualifies.
  One left in a shader/attachment layout by a direct-queue list must be transitioned back first, or uploaded inline (`cmd.upload.bytes_to_texture` drives the barrier).
  `cmd.prepare_for_async` asks for that transition.
- **Resource lifetime spans the copy queue.**
  The copy queue is decoupled from epochs, so a buffer whose last reference is dropped while an async upload to it is still in flight must not be freed when its epoch retires.
  Deferred deletion carries a second gate: each expiring resource is tagged with the buffer's `_pending_async_upload_value`.
  `process_completed_epochs` holds it back on a re-checked `copy_deferred` list until the copy fence reaches that value.
  See [`dx12_epoch.hh`](../../backends/dx12/src/shaped-graphics/backends/dx12/dx12_epoch.hh)
  / [`dx12_epoch.cc`](../../backends/dx12/src/shaped-graphics/backends/dx12/dx12_epoch.cc).
- **A dropped upload still signals its value.**
  The job holds only a `std::weak_ptr<dx12_buffer const>`, locked at admission.
  If every handle was dropped, or the storage expired, before the actor got there, `admit_pending` skips the copy — a large upload to a released buffer never stages or blocks.
  It still folds the job's completion value into a window, so `submit_window` signals the copy fence up to it.
  That is mandatory: the fence is monotonic, and both the lifetime gate above and any forward reader stamped with the value wait on it, so a hole would hang them.
  A window whose jobs were all dropped still submits an empty list and signals.
  Only the `CopyBufferRegion` and the reverse `wait_token` fold are skipped, since no copy means no reverse hazard.
- **A dropped handle is not a dropped upload when a submitted list waits on it.**
  A list folds its waits at submit and drops its handles on the way out, so the GPU may still read a buffer nobody holds.
  Skipping that copy would satisfy the list's wait on bytes never written.
  So every list stamps the values it waits on into the timeline's `awaited_value`, and the actor copies an awaited job whatever its handles say.
  It writes through the job's own reference to the storage, captured at enqueue; the lifetime gate keeps that storage until the value is signaled anyway.
  The reading is exact: a list needs a handle to touch the resource, so once the last one is gone no new reader can appear.
- **A skipped job keeps its family's order.**
  A window signals the highest value it finished, so a skipped job folded into the open window ahead of an earlier job of its family that is packed later would mark that copy done before it ran.
  So a skipped job with earlier work of its family still active waits behind it as an empty entry, and folds only when the scheduler reaches it.
  vulkan has the same rule in its retire pass, where only a family head retires.
- **The staging window resizes at runtime.**
  `ctx.upload.set_async_window_size(bytes)` records a new window size, which the copy actor adopts at the top of its next process cycle, between windows.
  It submits any open window, fully drains the copy queue so no in-flight window still reads the old buffer, then rebuilds the triple-buffered staging buffer at `bytes * 3`.
  The per-slot allocators and the reused command list survive; only staging memory changes.
  Applied before the next upload is staged, so in-flight uploads are unaffected.
- The public facade is [`upload.hh`](../../src/shaped-graphics/context/upload.hh), reached as `ctx.upload` — see [context](context.md).

## vulkan implementation

The shape is dx12's; two things differ and both concern textures.

- **The transfer queue never moves a layout.**
  A texture a list has used is put in the layout the copy needs by the *direct* queue, before the transfer is enqueued,
  and the semaphore that orders this submit after that one also makes its writes visible here.
  Moving the layout on the transfer queue instead is wrong for a reason the GPU has no part in: the validation layer
  tracks image layouts in `vkQueueSubmit` **call** order, so it reported a mismatch a correct program could not avoid.
  A transfer that moves no layout has nothing for it to disagree with.
  See [barriers](barriers.md#the-transfer-queue-never-moves-a-layout--the-direct-queue-settles-it-first).
- **A fresh texture's first upload submits its one-time transition out of `UNDEFINED` on the transfer queue**, from the
  enqueueing thread and under the submission lock, before the enqueue returns.
  That puts it ahead, in host submit order, of every submit that trusts the layout it leaves — which is the order the
  validation layer checks.
  So creating a texture and uploading into it costs no direct-queue submit.
  See [barriers](barriers.md#a-texture-starts-in-a-real-layout-and-gets-there-once).
- **A texture takes the same per-resource stamps a buffer does**, in both directions, so an async texture transfer is ordered
  against command lists exactly as an async buffer transfer is.

Interleaving a command list with an async transfer of one texture is therefore supported on both backends.

## See also

- [context](context.md) — the scope this hangs off, and how it relates to the other five.
- [inline upload](upload.inline.md) — the main-queue, record-in-list sibling; async's counterpart.
- [async download](download.async.md) — the GPU→CPU mirror; it reuses these per-buffer stamps with the forward/reverse roles swapped, plus a CPU memcpy completion step.
- [inline download](download.inline.md) — why its ring needs per-epoch counters that async does not.
- [epochs](epochs.md) — the main-queue timeline; async upload is deliberately decoupled from it.
- [threading](threading.md) — the `cc::threaded_actor` the copy runs on, and what a build without threads must pump.
- [cheat-sheet](../../cheat-sheet.md) — the upload/download API at a glance.
