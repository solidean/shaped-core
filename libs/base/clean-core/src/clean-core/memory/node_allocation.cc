#include "node_allocation.hh"

#include <clean-core/math/bit.hh>
#include <clean-core/memory/allocation.hh>
#include <clean-core/thread/atomic.hh>

using namespace cc::primitive_defines;

namespace
{

// forward declaration
byte* system_allocate_node_bytes_large(cc::node_class_index idx, isize size_bytes, isize alignment, void* userdata);
void system_deallocate_node_bytes_large(byte* ptr, cc::node_class_index idx, void* userdata);
byte* system_refill_slabs_and_allocate_node_bytes(cc::node_allocator::slab_info& slabs,
                                                  cc::node_class_index idx,
                                                  void* userdata);

// forward declaration of the system node memory resource (defined below)
extern cc::node_memory_resource system_node_memory_resource;

/// The owning allocator's slab_info, stamped at refill and adoption; read only by an owner free into a full slab.
cc::node_allocator::slab_info*& node_slab_allocator_for_base(byte* base)
{
    return *reinterpret_cast<cc::node_allocator::slab_info**>(base + cc::node_slab_allocator_offset); // NOLINT
}

/// The link through the allocator's available stack.
byte*& node_slab_available_next_for_base(byte* base)
{
    return *reinterpret_cast<byte**>(base + cc::node_slab_available_next_offset); // NOLINT
}

/// Push a slab with free slots onto its allocator's available stack; it must be neither the head nor marked full.
void node_push_available(cc::node_allocator::slab_info& slabs, cc::node_class_index idx, byte* slab)
{
    node_slab_available_next_for_base(slab) = slabs.available[isize(idx)];
    slabs.available[isize(idx)] = slab;
}

/// Mark one of this thread's slabs full: off the available stack, so the owner's next free into it lists it again.
/// Valid only for a slab whose local is empty.
/// Threaded, the mark is the owner stamp's full bit, so the owner's free path stays one compare; single-threaded, it is local's bit 0.
void node_slab_mark_full(byte* base)
{
#if CC_HAS_THREADS
    // atomic for the remote frees reading the stamp concurrently; any value it takes routes them to remote
    cc::atomic_ref<u32>(*cc::node_slab_owner_for_base(base))
        .store(cc::node_owner_token() | cc::node_slab_owner_full, cc::memory_order_relaxed);
#else
    *cc::node_slab_freemap_for_base(base) = cc::node_slab_full_mark;
#endif
}

/// Clear a slab's full mark, if it has one; the slab must be this thread's.
void node_slab_clear_full(byte* base)
{
#if CC_HAS_THREADS
    cc::atomic_ref<u32>(*cc::node_slab_owner_for_base(base)).store(cc::node_owner_token(), cc::memory_order_relaxed);
#else
    *cc::node_slab_freemap_for_base(base) &= ~cc::node_slab_full_mark;
#endif
}

/// A slab's free slots in local, without a full mark.
u64 node_slab_free_bits(byte* base)
{
#if CC_HAS_THREADS
    return *cc::node_slab_freemap_for_base(base);
#else
    return *cc::node_slab_freemap_for_base(base) & ~cc::node_slab_full_mark;
#endif
}

/// Splice a slab into the class's ring after the hand, and move the hand onto it, so the next walk carries on past it.
/// Stamps the slab with the allocator; the caller decides whether it becomes the head.
/// Frontend-agnostic, and used by both fresh refill and orphan adoption.
void node_splice_slab(cc::node_allocator::slab_info& slabs, cc::node_class_index idx, byte* new_slab)
{
    byte*& hand = slabs.hand[isize(idx)];
    if (hand == nullptr) // first slab for this class: a self-cycle
        *cc::node_slab_next_ptr_for_base(new_slab) = new_slab;
    else
    {
        *cc::node_slab_next_ptr_for_base(new_slab) = cc::node_slab_next_for_base(hand);
        *cc::node_slab_next_ptr_for_base(hand) = new_slab;
    }
    hand = new_slab;
    node_slab_allocator_for_base(new_slab) = &slabs;
}

/// Drain a slab's remote frees into local and report whether every usable slot is now free, i.e. no live node points into it.
/// The single-threaded frontend has no remote to drain.
bool node_slab_drain_and_is_fully_free(byte* base, cc::node_class_index idx)
{
#if CC_HAS_THREADS
    *cc::node_slab_freemap_for_base(base)
        |= cc::atomic_ref<u64>(*cc::node_slab_remote_for_base(base, idx)).exchange(0, cc::memory_order_acquire);
#endif
    return node_slab_free_bits(base) == cc::node_seed_local_freemaps[isize(idx)];
}

/// Return a slab to the backing resource.
/// Valid only for a fully-free slab: no live node may point into it.
void node_free_slab_to_backing(byte* base, cc::node_class_index idx)
{
    isize const slab_size = cc::node_slab_size_bytes_for_class(idx);
    cc::default_memory_resource->deallocate_bytes(base, slab_size, slab_size, cc::default_memory_resource->userdata);
}

// how many cold-path (ring-exhaustion) entries to skip between trim sweeps, per class, at the least: a ring longer than that waits for its length.
// trim is a rare O(ring) sweep, so it is amortized.
// a long-lived thread with a stable working set never produces a fully-free slab, so it never actually frees anything however often the sweep runs.
constexpr u32 node_trim_period = 64;

// how many slabs one walk for remote frees visits before it refills: the walk is a clock hand, resuming where the last one stopped.
// owner frees never wait for it, they list their slab at once; only a remote free into a full slab waits for the hand.
// a lap takes ring / limit exhaustions, each adding at most one slab, so the slabs added while a remote free waits stay under 1 / limit of the ring: 12.5% at 8.
constexpr int node_walk_limit = 8;

/// Reclaim surplus fully-free slabs of a class back to the backing resource, keeping the ring non-empty and
/// retaining exactly one fully-free slab as a spare (so steady churn never re-mallocs). Cold path only.
/// Relinks the ring in place, however long it is, and rebuilds the available stack, so the remote frees it drained are listed too.
void node_trim_ring(cc::node_allocator::slab_info& slabs, cc::node_class_index idx)
{
    byte* const start = slabs.hand[isize(idx)];
    if (start == nullptr)
        return;

    byte* const old_head = slabs.slab_base[isize(idx)];
    byte*& available = slabs.available[isize(idx)];
    available = nullptr;

    // survivors = every non-fully-free slab, plus the first fully-free one as a spare; free the rest.
    byte* first = nullptr;
    byte* last = nullptr;
    bool head_survives = false;
    bool kept_spare = false;
    u32 count = 0;
    for (byte* cur = start;;)
    {
        byte* const next = cc::node_slab_next_for_base(cur); // read before a free clobbers it
        if (node_slab_drain_and_is_fully_free(cur, idx) && cc::exchange(kept_spare, true))
            node_free_slab_to_backing(cur, idx);
        else
        {
            // every survivor but the head is listed if it has room and marked full if not; the head is never marked
            if (cur == old_head)
                head_survives = true;
            else if (node_slab_free_bits(cur) != 0)
            {
                node_slab_clear_full(cur);
                node_push_available(slabs, idx, cur);
            }
            else
                node_slab_mark_full(cur);

            if (last == nullptr)
                first = cur;
            else
                *cc::node_slab_next_ptr_for_base(last) = cur;
            last = cur;
            ++count;
        }
        if (next == start)
            break;
        cur = next;
    }
    *cc::node_slab_next_ptr_for_base(last) = first;
    slabs.hand[isize(idx)] = first;

    if (!head_survives)
    {
        // it was fully free beside the spare, which is listed then
        CC_ASSERT(available != nullptr, "a freed head leaves a spare with room");
        slabs.slab_base[isize(idx)] = available;
        available = node_slab_available_next_for_base(available);
    }

    // an exhaustion adds at most one slab, so a sweep of a ring is paid by as many exhaustions as it is long
    slabs.trim_gate[isize(idx)] = 0;
    slabs.trim_at[isize(idx)] = cc::max(node_trim_period, count);
}

#if CC_HAS_THREADS
// ---- slab lifecycle across threads: orphan bins + reclamation helpers ---------------------------------
// The lifecycle this implements — abandonment at thread exit, the per-class orphan bin, adoption on refill — is in libs/base/clean-core/docs/systems/node-allocation.md.
//
// The bin is a constinit cc::atomic_flag spinlock rather than a std::mutex: it is trivially destructible and never torn down.
// So the main thread's tls_allocator can reclaim safely even during static teardown, where a std::mutex static might already be destroyed.
// Abandonment and adoption are rare and latency-tolerant, so a spinlock's short holds are fine.
// The lock's release/acquire is the sole ordering for the handoff of a slab's local/owner/next fields between the exiting thread and a future adopter.
struct slab_orphan_bin
{
    cc::atomic_flag lock_flag; // C++20: default-cleared, trivially destructible
    byte* head = nullptr;      // singly-linked via each slab's next field; nullptr-terminated (not a ring)

    void lock()
    {
        while (lock_flag.test_and_set(cc::memory_order_acquire))
            ; // spin: held only for a handful of pointer ops (plus, on reclaim, a rare backing free)
    }
    void unlock() { lock_flag.clear(cc::memory_order_release); }
};

constinit slab_orphan_bin s_orphans[isize(cc::node_class_index::small_count)] = {};

/// Push an owned slab onto its class's orphan bin.
/// The bin lock must already be held.
void push_orphan_locked(cc::node_class_index idx, byte* slab)
{
    auto& bin = s_orphans[isize(idx)];
    *cc::node_slab_next_ptr_for_base(slab) = bin.head;
    bin.head = slab;
}

/// Pop one orphan of the given class, or nullptr if the bin is empty.
/// Takes the bin lock internally.
byte* pop_orphan(cc::node_class_index idx)
{
    auto& bin = s_orphans[isize(idx)];
    bin.lock();
    byte* const slab = bin.head;
    if (slab != nullptr)
        bin.head = cc::node_slab_next_for_base(slab);
    bin.unlock();
    return slab;
}

/// Reclaim a thread's retained slabs at allocator teardown (exit-only). Per class: drain each slab's remote
/// into local; fully-free slabs go back to backing, the rest are orphaned for a later thread to adopt.
void system_reclaim_slabs(cc::node_allocator::slab_info& slabs, void* userdata)
{
    CC_UNUSED(userdata);
    for (isize ci = 0; ci < isize(cc::node_class_index::small_count); ++ci)
    {
        auto const idx = cc::node_class_index(ci);
        byte* const hand = slabs.hand[ci];
        if (hand == nullptr)
            continue;

        // one lock per class: a single release publishes every pushed slab to a future adopter
        auto& bin = s_orphans[ci];
        bin.lock();
        byte* cur = hand;
        do
        {
            byte* const nxt = cc::node_slab_next_for_base(cur); // read next before push/free clobbers cur
            if (node_slab_drain_and_is_fully_free(cur, idx))
                node_free_slab_to_backing(cur, idx);
            else
            {
                CC_ASSERT((*cc::node_slab_owner_for_base(cur) & ~cc::node_slab_owner_full) == cc::node_owner_token(),
                          "reclaim must only orphan slabs still owned by the calling thread");
                // this thread may still free into the slab after its allocator is gone, from a thread_local destroyed later.
                // the orphan stamp no thread holds routes that free to remote, where the adopter drains it, instead of a plain write racing the adoption.
                // atomic for the remote frees reading the stamp concurrently; this thread's own later frees see it in program order.
                cc::atomic_ref<u32>(*cc::node_slab_owner_for_base(cur)).store(cc::node_orphan_owner, cc::memory_order_relaxed);
                push_orphan_locked(idx, cur);
            }
            cur = nxt;
        } while (cur != hand);
        bin.unlock();

        slabs.slab_base[ci] = nullptr;
        slabs.hand[ci] = nullptr;
        slabs.available[ci] = nullptr;
    }
}
#endif // CC_HAS_THREADS

/// The system resource's per-thread allocator, plus self-deregistration.
/// This is the one allocator that stays installed as the thread default until thread exit, so a plain ~node_allocator assert would fire on it.
/// Clearing the slot here is sound precisely where the general case is not: this wrapper is itself thread_local, so its dtor provably runs on the one thread whose slot it clears.
/// impl::default_node_alloc is trivially destructible, so its storage outlives this dtor on both the Itanium and MSVC TLS teardown paths.
struct tls_default_allocator
{
    // node_allocator's resource ctor is explicit, so the initializer names the type — copy-list-init
    // (`= {…}`) will not pick it.
    cc::node_allocator alloc = cc::node_allocator(&system_node_memory_resource);

    ~tls_default_allocator()
    {
        if (cc::impl::default_node_alloc == &alloc)
            cc::impl::default_node_alloc = nullptr;
    }
};

/// Returns a thread-local node_allocator for the system node memory resource.
/// The allocator is lazy-initialized with all slabs nullptr.
cc::node_allocator& system_get_allocator(void* userdata)
{
    CC_UNUSED(userdata);
    thread_local tls_default_allocator tls_allocator;
    return tls_allocator.alloc;
}

// 24-byte large-node header, sitting immediately BEFORE the returned payload: [size][alignment][resource*].
// The resource pointer is at payload-8 so node_allocation_free_large can recover it (see its contract).
constexpr isize node_large_header_size = 24;

/// Allocates a large node (> small_max) from the system memory resource.
/// Layout: allocate a block aligned to `alignment`, place the payload at the first aligned offset that leaves room for the 24-byte header, and write the header in the 24 bytes right before it.
/// So the payload honors any power-of-two alignment, not just 8, while keeping resource* at payload-8.
byte* system_allocate_node_bytes_large(cc::node_class_index idx, isize size_bytes, isize alignment, void* userdata)
{
    CC_UNUSED(idx); // not needed for system allocator
    CC_UNUSED(userdata);

    // bump alignment to at least 8 bytes (the header fields are 8-byte writes); must be a power of two
    alignment = cc::max(alignment, isize(8));

    // payload offset: the first `alignment`-aligned point with >= header_size bytes ahead of it for the header.
    // the block itself is `alignment`-aligned, so this offset is a multiple of alignment and the payload is aligned too.
    // alignment 8 gives 24, alignment 16 gives 32, and so on.
    isize const payload_offset = cc::align_up(node_large_header_size, alignment);
    isize const total_size = payload_offset + size_bytes;

    // allocate from system memory resource, aligned so the payload lands on an `alignment` boundary
    byte* alloc_ptr = nullptr;
    isize const actual_size = cc::default_memory_resource->allocate_bytes(&alloc_ptr, total_size, total_size, alignment,
                                                                          cc::default_memory_resource->userdata);
    CC_ASSERT(actual_size >= total_size, "system allocator must allocate at least the requested size");
    CC_ASSERT(alloc_ptr != nullptr, "system allocator must return non-null for non-zero size");

    byte* const payload = alloc_ptr + payload_offset;
    CC_ASSERT(cc::is_aligned(payload, alignment), "large-node payload must honor the requested alignment");

    // write the header in the 24 bytes right before the payload: [size][alignment][resource*]
    *reinterpret_cast<isize*>(payload - 24) = size_bytes;                                      // NOLINT
    *reinterpret_cast<isize*>(payload - 16) = alignment;                                       // NOLINT
    *reinterpret_cast<cc::node_memory_resource**>(payload - 8) = &system_node_memory_resource; // NOLINT

    return payload;
}

/// Deallocates a large node (> small_max) by reading the header and calling into system memory resource.
void system_deallocate_node_bytes_large(byte* ptr, cc::node_class_index idx, void* userdata)
{
    CC_UNUSED(idx); // not needed for system allocator
    CC_UNUSED(userdata);

    // read the header from the 24 bytes before the payload: [size][alignment][resource*]
    isize const size_bytes = *reinterpret_cast<isize*>(ptr - 24);                 // NOLINT
    isize const alignment = *reinterpret_cast<isize*>(ptr - 16);                  // NOLINT
    auto const resource = *reinterpret_cast<cc::node_memory_resource**>(ptr - 8); // NOLINT

    CC_ASSERT(resource == &system_node_memory_resource, "resource mismatch in large node deallocation");

    // recover the original allocation: the payload sits `payload_offset` into it (same formula as alloc)
    isize const payload_offset = cc::align_up(node_large_header_size, alignment);
    byte* const alloc_ptr = ptr - payload_offset;
    isize const total_size = payload_offset + size_bytes;
    cc::default_memory_resource->deallocate_bytes(alloc_ptr, total_size, alignment,
                                                  cc::default_memory_resource->userdata);
}

/// Refills slabs for a given size class by allocating a new slab from the system memory resource.
/// Initializes the metadata (local freemap from the consteval seed mask; threaded: remote=0, owner stamped),
/// splices the new slab into the ring as the new head (retaining previous slabs), and allocates one slot.
byte* system_refill_slabs_and_allocate_node_bytes(cc::node_allocator::slab_info& slabs,
                                                  cc::node_class_index idx,
                                                  void* userdata)
{
    CC_UNUSED(userdata);

#if CC_HAS_THREADS
    // adoption: reuse an orphaned slab of this class (abandoned by an exited thread) before mallocing fresh.
    if (byte* const orphan = pop_orphan(idx); orphan != nullptr)
    {
        // take ownership.
        // atomic store because remote-freeing threads read owner_id concurrently on their free path: they route to remote whichever value they see, but the write must not tear.
        cc::atomic_ref<u32>(*cc::node_slab_owner_for_base(orphan)).store(cc::node_owner_token(), cc::memory_order_relaxed);
        // drain remote frees accumulated while orphaned into local
        u64 local = *cc::node_slab_freemap_for_base(orphan);
        local |= cc::atomic_ref<u64>(*cc::node_slab_remote_for_base(orphan, idx)).exchange(0, cc::memory_order_acquire);
        // track it in the ring regardless of capacity (future remote frees drain on the cold walk)
        node_splice_slab(slabs, idx, orphan);
        if (local != 0) // adopted a slab with capacity: allocate from it and we are done
        {
            auto const slot_idx = cc::count_trailing_zeroes(local);
            *cc::node_slab_freemap_for_base(orphan) = local & ~(u64(1) << slot_idx);
            slabs.slab_base[isize(idx)] = orphan;
            return cc::node_slot_ptr_for(orphan, idx, slot_idx);
        }
        // orphan was full (all slots handed to others): marked, so our first free into it lists it, and on to a fresh slab for this alloc
        *cc::node_slab_freemap_for_base(orphan) = 0;
        node_slab_mark_full(orphan);
    }
#endif

    // allocate a new slab from the system memory resource
    isize const slab_size = cc::node_slab_size_bytes_for_class(idx);
    isize const slab_alignment = slab_size; // slabs are aligned to their own size

    byte* new_slab = nullptr;
    isize const actual_size = cc::default_memory_resource->allocate_bytes(
        &new_slab, slab_size, slab_size, slab_alignment, cc::default_memory_resource->userdata);
    CC_ASSERT(actual_size >= slab_size, "system allocator must allocate at least the requested slab size");
    CC_ASSERT(new_slab != nullptr, "system allocator must return non-null for slab allocation");
    CC_ASSERT(cc::is_aligned(new_slab, slab_alignment), "slab must be aligned to its own size");

    // initialize metadata: local freemap seeds the free slots (blocking the ones the metadata overlaps)
    u64 const initial_freemap = cc::node_seed_local_freemaps[isize(idx)];
    *cc::node_slab_freemap_for_base(new_slab) = initial_freemap;
#if CC_HAS_THREADS
    *cc::node_slab_remote_for_base(new_slab, idx) = 0;                // no remote frees yet
    *cc::node_slab_owner_for_base(new_slab) = cc::node_owner_token(); // stamp the hydrating thread
#endif

    // splice into the ring at the hand as the new head, retaining any previous slabs (they may hold free slots)
    node_splice_slab(slabs, idx, new_slab);
    slabs.slab_base[isize(idx)] = new_slab;

    // allocate the first free slot from the new slab (owner-only, non-atomic — we just created it)
    CC_ASSERT(initial_freemap != 0, "newly allocated slab must have at least one free slot");
    auto const slot_idx = cc::count_trailing_zeroes(initial_freemap);
    *cc::node_slab_freemap_for_base(new_slab) = initial_freemap & ~(u64(1) << slot_idx);

    return cc::node_slot_ptr_for(new_slab, idx, slot_idx);
}

constinit cc::node_memory_resource system_node_memory_resource = {
    .get_allocator = system_get_allocator,
    .allocate_node_bytes_large = system_allocate_node_bytes_large,
    .refill_slabs_and_allocate_node_bytes = system_refill_slabs_and_allocate_node_bytes,
    .deallocate_node_bytes_large = system_deallocate_node_bytes_large,
#if CC_HAS_THREADS
    .reclaim_slabs = system_reclaim_slabs,
#endif
    .userdata = nullptr,
};

} // namespace

constinit cc::node_memory_resource* const cc::default_node_memory_resource = &system_node_memory_resource;

#if CC_HAS_THREADS
u32 cc::impl::node_next_owner_id()
{
    // process-unique, never recycled: an id is never reused, so a free is never miscategorized.
    // ids are not reclaimed on thread exit (that leaks the thread's slabs -- a known, deferred follow-up).
    static cc::atomic<u32> s_next_owner_id = {1}; // 0 is reserved for "unassigned"
    u32 const id = s_next_owner_id.fetch_add(1, cc::memory_order_relaxed);
    CC_ASSERT(id != 0 && id < cc::node_slab_owner_full - 1,
              "node owner-id space exhausted (>2B threads ever); cross-thread-free after "
              "thread-exit is unsupported");
    return id;
}

isize cc::impl::node_orphan_slab_count()
{
    isize count = 0;
    for (isize ci = 0; ci < isize(cc::node_class_index::small_count); ++ci)
    {
        auto& bin = s_orphans[ci];
        bin.lock();
        for (byte* s = bin.head; s != nullptr; s = cc::node_slab_next_for_base(s))
            ++count;
        bin.unlock();
    }
    return count;
}
#endif

void cc::node_allocation_free_large(byte* ptr, node_class_index idx)
{
    CC_ASSERT(cc::is_aligned(ptr, 8), "large node allocations must be at least 8-byte aligned");

    // retrieve the resource pointer stored directly before the allocation
    auto const resource = *reinterpret_cast<cc::node_memory_resource**>(ptr - 8); // NOLINT
    CC_ASSERT(resource != nullptr, "resource pointer must be valid");
    CC_ASSERT(resource->deallocate_node_bytes_large != nullptr, "resource must implement deallocate_node_bytes_large");

    resource->deallocate_node_bytes_large(ptr, idx, resource->userdata);
}

byte* cc::node_allocator::allocate_node_bytes_large(node_class_index idx, isize size_bytes, isize alignment)
{
    CC_ASSERT(_resource != nullptr, "node_allocator must have a valid resource");
    CC_ASSERT(_resource->allocate_node_bytes_large != nullptr, "resource must implement allocate_node_bytes_large");
    return _resource->allocate_node_bytes_large(idx, size_bytes, alignment, _resource->userdata);
}

byte* cc::node_allocator::refill_slabs_and_allocate_node_bytes(node_class_index idx)
{
    CC_ASSERT(_resource != nullptr, "node_allocator must have a valid resource");
    CC_ASSERT(_resource->refill_slabs_and_allocate_node_bytes != nullptr, "resource must implement "
                                                                          "refill_slabs_and_allocate_node_bytes");
    return _resource->refill_slabs_and_allocate_node_bytes(_slabs, idx, _resource->userdata);
}

void cc::node_allocator::trim()
{
    for (isize ci = 0; ci < isize(cc::node_class_index::small_count); ++ci)
        node_trim_ring(_slabs, cc::node_class_index(ci));
}

byte* cc::node_allocator::allocate_node_bytes_non_fast(node_class_index idx)
{
    // rare, gated trim: return surplus fully-free slabs (from a past watermark) to the backing resource.
    // cold path only, so the hot alloc/free codegen is unchanged; a stable working set never trims (no slab
    // is ever fully free), so long-lived threads pay nothing but an occasional cheap counter bump + walk.
    if (_slabs.slab_base[isize(idx)] != nullptr
        && ++_slabs.trim_gate[isize(idx)] >= cc::max(node_trim_period, _slabs.trim_at[isize(idx)]))
        node_trim_ring(_slabs, idx);

    byte* const head = _slabs.slab_base[isize(idx)];
    if (head == nullptr) [[unlikely]]
        return this->refill_slabs_and_allocate_node_bytes(idx);

    // take a slot from a slab whose local just showed room, the head itself included; the head is never marked
    auto const take = [&](byte* base, u64 freemap)
    {
        _slabs.slab_base[isize(idx)] = base;
        auto const slot_idx = cc::count_trailing_zeroes(freemap);
        *cc::node_slab_freemap_for_base(base) = freemap & ~(u64(1) << slot_idx); // owner-only, non-atomic
        return cc::node_slot_ptr_for(base, idx, slot_idx);
    };

#if CC_HAS_THREADS
    // drain a slab's remote frees, if it has any; the plain load first keeps a slab without them free of a locked instruction.
    // a free that lands after the load waits for the next lap.
    auto const drain_remote = [&](byte* base) -> u64
    {
        auto remote = cc::atomic_ref<u64>(*cc::node_slab_remote_for_base(base, idx));
        return remote.load(cc::memory_order_relaxed) != 0 ? remote.exchange(0, cc::memory_order_acquire) : 0;
    };

#endif

    // the head's local just emptied, which is why the fast path fell through, unless the trim above chose a new head with room
    if (u64 const freemap = *cc::node_slab_freemap_for_base(head); freemap != 0)
        return take(head, freemap);

#if CC_HAS_THREADS
    // the head's own remote frees come first
    if (u64 const freemap = drain_remote(head); freemap != 0)
        return take(head, freemap);
#endif

    // the head is full: marked, so the first owner free into it lists it again
    node_slab_mark_full(head);

    // a slab an owner free listed: room for certain, and no search
    if (byte* const listed = _slabs.available[isize(idx)]; listed != nullptr)
    {
        _slabs.available[isize(idx)] = node_slab_available_next_for_base(listed);
        u64 const freemap = *cc::node_slab_freemap_for_base(listed);
        CC_ASSERT(freemap != 0 && freemap == node_slab_free_bits(listed), "a listed slab must have room and no full "
                                                                          "mark");
        return take(listed, freemap);
    }

#if CC_HAS_THREADS
    // no owner free left room, so only remote frees can have: walk at most node_walk_limit slabs on from the hand.
    // the available stack is empty, so every slab the walk meets is marked full; one with remote frees loses its mark and becomes the head.
    // a walk that finds nothing leaves the hand on the last slab it visited, so the refill splices the new slab in there and the next walk carries on past it.
    byte*& hand = _slabs.hand[isize(idx)];
    byte* const start = hand;
    for (int visited = 0; visited < node_walk_limit; ++visited)
    {
        hand = cc::node_slab_next_for_base(hand);
        CC_ASSERT(hand != nullptr, "the slab ring must be a cycling single-linked-list. indicates a "
                                   "node_memory_resource bug.");
        if (u64 const freemap = drain_remote(hand); freemap != 0)
        {
            node_slab_clear_full(hand);
            return take(hand, freemap);
        }
        if (hand == start)
            break;
    }
#endif

    // nothing has room (local + remote) => request a new slab, spliced in at the hand
    return this->refill_slabs_and_allocate_node_bytes(idx);
}

void cc::node_allocation_free_into_full(byte* base, node_class_index idx, u64 slot_bit)
{
    node_slab_clear_full(base);
    auto const freemap = cc::node_slab_freemap_for_base(base);
    CC_ASSERT((*freemap & slot_bit) == 0, "node is already freed. double-delete or corruption?");
    *freemap |= slot_bit;
    node_push_available(*node_slab_allocator_for_base(base), idx, base);
}

cc::node_allocator* cc::impl::node_alloc_hydrate_default()
{
    auto* const a = &cc::default_node_memory_resource->get_allocator(cc::default_node_memory_resource->userdata);
    cc::impl::default_node_alloc = a;
    return a;
}

void cc::set_default_node_allocator(cc::node_allocator* alloc)
{
    cc::impl::default_node_alloc = alloc;
}

cc::node_allocator* cc::get_default_node_allocator()
{
    return cc::impl::default_node_alloc;
}

cc::node_allocator::~node_allocator()
{
    // A destroyed allocator that is still installed leaves the slot dangling, and the next alloc on this thread hands out slots from freed slabs.
    // Best-effort: only this thread's slot is visible, so a cross-thread install/destroy still slips through.
    // The system's own thread-default is exempt, because tls_default_allocator clears the slot before we get here.
    CC_ASSERT(cc::impl::default_node_alloc != this,
              "node allocator destroyed while still installed as this thread's default -- deregister it first "
              "(set_default_node_allocator / scoped_default_node_allocator)");

#if CC_HAS_THREADS
    // hand our retained slabs back to the resource so later threads adopt them instead of leaking.
    // no-op for resources without the hook (they keep today's leak-on-exit behavior).
    if (_resource != nullptr && _resource->reclaim_slabs != nullptr)
        _resource->reclaim_slabs(_slabs, _resource->userdata);
#endif
}
