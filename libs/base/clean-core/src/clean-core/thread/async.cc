#include <clean-core/common/time.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/error/exception.hh> // std::exception, to classify one that escaped a compute frame
#include <clean-core/error/exception_base.hh>
#include <clean-core/memory/node_allocation.hh>
#include <clean-core/thread/async.hh>
#include <clean-core/thread/async_backlog.hh>
#include <clean-core/thread/async_node.hh>
#include <clean-core/thread/impl/async_parker.hh>
#include <clean-core/thread/impl/async_tls.hh>
#include <clean-core/thread/thread.hh>
#include <clean-core/thread/thread_bound_scheduler.hh>
#include <clean-core/thread/thread_pump.hh>

using namespace cc::primitive_defines;

// Untemplated core of the async runtime: the per-thread scheduler binding, the singlethreaded scheduler pump, and the node state machine / poll loop.
// See async_node.hh for the shape and invariants, and libs/base/clean-core/docs/systems/async.md for the model.
//
// Concurrency model (safe to drive from many threads):
//   * a per-node spinlock (the low bit of the packed state/ops control word) serializes state transitions and
//     continuation/subscription bookkeeping;
//   * that word stays atomic for lock-free is_ready()/is_cold() reads;
//   * at most one thread polls a node (try_begin_running), and a completing dependency that wakes a running
//     node sets the wake-pending bit instead of enqueuing a second copy, so the active poller re-polls;
//   * the lock is never held across the user compute frame;
//   * continuations are weak_ptrs, so a wake can never touch a dependent torn down concurrently.

// The one per-thread block the async runtime reads (impl/async_tls.hh).
// thread_local even without threads: a single-threaded build just has one slot.
thread_local cc::impl::async_tls_block cc::impl::s_async_tls = {};

namespace
{
// Process-wide compute and io schedulers: where unhomed work routes when it cannot run on the current thread.
// Read-mostly, installed once at startup.
// Atomic so installation is visible to worker threads without extra synchronization.
cc::atomic<cc::async_scheduler*> s_compute_scheduler = {nullptr};
cc::atomic<cc::async_scheduler*> s_io_scheduler = {nullptr};

// spilled dependency-list nodes come from the node slab allocator (wait-free free, cross-thread safe): a node
// parked by one worker may be re-polled/torn down by another, which then frees these on a different thread.
cc::impl::async_dep_list_node* dep_alloc_node(u64 dep_word)
{
    constexpr auto idx = cc::node_class_index_for<cc::impl::async_dep_list_node>();
    auto* raw = cc::default_node_allocator().allocate_node_bytes(idx, sizeof(cc::impl::async_dep_list_node),
                                                                 alignof(cc::impl::async_dep_list_node));
    return new (cc::placement_new, raw) cc::impl::async_dep_list_node{dep_word, nullptr};
}

void dep_free_node(cc::impl::async_dep_list_node* n)
{
    // async_dep_list_node is trivially destructible (u64 + raw ptr), so no explicit dtor call is needed
    cc::node_allocation_free(reinterpret_cast<byte*>(n), cc::node_class_index_for<cc::impl::async_dep_list_node>());
}

// spilled continuation cells share the same wait-free node slab (a node parked by one worker may be
// re-polled / torn down by another, freeing these on a different thread).
cc::impl::async_cont_cell* cont_alloc_cell()
{
    constexpr auto idx = cc::node_class_index_for<cc::impl::async_cont_cell>();
    auto* raw = cc::default_node_allocator().allocate_node_bytes(idx, sizeof(cc::impl::async_cont_cell),
                                                                 alignof(cc::impl::async_cont_cell));
    return new (cc::placement_new, raw) cc::impl::async_cont_cell();
}

void cont_free_cell(cc::impl::async_cont_cell* c)
{
    if (c->_fn == nullptr) // weak-dependent cell: end the weak's lifetime (dec_weak, maybe free that node)
    {
        using weak_t = cc::async_node_weak;
        c->_weak.~weak_t();
    }
    c->~async_cont_cell();
    cc::node_allocation_free(reinterpret_cast<byte*>(c), cc::node_class_index_for<cc::impl::async_cont_cell>());
}

// Per-worker recursion depth of the eager depth-first dep drive, where poll() calls a dependency's poll().
// Caps the native stack at graph depth; past the cap we fall back to subscribe+park, which uses no extra stack.
constexpr int async_max_inline_depth = 128;

struct inline_depth_guard
{
    inline_depth_guard() { ++cc::impl::async_tls().inline_depth; }
    ~inline_depth_guard() { --cc::impl::async_tls().inline_depth; }
    inline_depth_guard(inline_depth_guard const&) = delete;
    inline_depth_guard& operator=(inline_depth_guard const&) = delete;
};
} // namespace

// ============================================================================
// scheduler seam
// ============================================================================

cc::async_scheduler& cc::async_scheduler::current()
{
    auto* const s = cc::impl::async_tls().scheduler;
    CC_ASSERT(s != nullptr, "no async worker scope active on this thread");
    return *s;
}

cc::async_scheduler* cc::async_scheduler::current_or_null()
{
    return cc::impl::async_tls().scheduler;
}

cc::async_scheduler::~async_scheduler()
{
    CC_ASSERT(_homed_nodes.load(cc::memory_order_acquire) == 0,
              "a scheduler was destroyed while nodes homed to it are still alive — a wake would submit to it; resolve "
              "or drop every node homed to a scheduler before destroying it");
}

void cc::async_scheduler::set_compute(async_scheduler* sched)
{
    s_compute_scheduler.store(sched, cc::memory_order_release);
}

cc::async_scheduler* cc::async_scheduler::compute_or_null()
{
    return s_compute_scheduler.load(cc::memory_order_acquire);
}

void cc::async_scheduler::set_io(async_scheduler* sched)
{
    s_io_scheduler.store(sched, cc::memory_order_release);
}

cc::async_scheduler* cc::async_scheduler::io_or_null()
{
    return s_io_scheduler.load(cc::memory_order_acquire);
}

cc::async_worker_scope::async_worker_scope(cc::async_scheduler& scheduler) : _previous(cc::impl::async_tls().scheduler)
{
    cc::impl::async_tls().scheduler = &scheduler;
}

cc::async_worker_scope::~async_worker_scope()
{
    cc::impl::async_tls().scheduler = _previous;
}

cc::async_no_worker_scope::async_no_worker_scope() : _previous(cc::impl::async_tls().scheduler)
{
    cc::impl::async_tls().scheduler = nullptr;
}

cc::async_no_worker_scope::~async_no_worker_scope()
{
    cc::impl::async_tls().scheduler = _previous;
}

void cc::singlethreaded_scheduler::enqueue(async_node_ptr node)
{
    _queue.push_back(cc::move(node));
}

bool cc::singlethreaded_scheduler::run_one()
{
    if (_queue.empty())
        return false;

    auto node = cc::move(_queue.back()); // keep it alive across the poll, then release our queue ref
    _queue.remove_back();

    // Bound for the poll, so a node homed here recognizes its home: pumped from an unbound thread, it would be refused and
    // its queue entry dropped while it stays `scheduled`, which nothing ever queues again.
    async_worker_scope const scope(*this);
    impl::async_poll_work_item(*node);
    return true;
}

void cc::singlethreaded_scheduler::run_until(cc::function_ref<bool()> done)
{
    while (!done() && run_one())
    {
    }
}

bool cc::singlethreaded_scheduler::try_run_one()
{
    async_worker_scope const scope(*this); // nests harmlessly if this scheduler is already bound here
    return run_one();
}

void cc::singlethreaded_scheduler::participate_until_ready(async_node_base& root)
{
    async_worker_scope const scope(*this);

    root.schedule();
    run_until([&] { return root.is_ready(); });

    // Pump anything still queued out of the `scheduled` state before we stop driving.
    // run_until stops the moment `root` is ready, which can strand a node that MIGRATED into our queue mid-drive.
    // schedule() / schedule_on() are idempotent on `scheduled`, so no other scheduler could reclaim it and a wait on it would hang.
    // Draining with our worker scope still bound settles each such node — completed, or re-parked as `blocked` and re-woken onto whichever scheduler finishes its dependency.
    drain();
}

// ============================================================================
// the ambient scheduler
// ============================================================================

void cc::install_compute_async_scheduler(async_scheduler& scheduler)
{
    CC_ASSERT(async_scheduler::compute_or_null() == nullptr,
              "a compute async scheduler is already installed; overriding a live one is almost never correct "
              "(uninstall it first, or use scoped_compute_async_scheduler)");
    async_scheduler::set_compute(&scheduler);
}

void cc::uninstall_compute_async_scheduler(async_scheduler& scheduler)
{
    CC_ASSERT(async_scheduler::compute_or_null() == &scheduler, "uninstall_compute_async_scheduler: this scheduler is "
                                                                "not the currently installed compute scheduler");
    CC_UNUSED(scheduler);
    async_scheduler::set_compute(nullptr);
}

void cc::install_io_async_scheduler(async_scheduler& scheduler)
{
    CC_ASSERT(async_scheduler::io_or_null() == nullptr, "an io async scheduler is already installed (uninstall it "
                                                        "first, or use scoped_io_async_scheduler)");
    async_scheduler::set_io(&scheduler);
}

void cc::uninstall_io_async_scheduler(async_scheduler& scheduler)
{
    CC_ASSERT(async_scheduler::io_or_null() == &scheduler, "uninstall_io_async_scheduler: this scheduler is not the "
                                                           "currently installed io scheduler");
    CC_UNUSED(scheduler);
    async_scheduler::set_io(nullptr);
}

cc::async_scheduler& cc::compute_scheduler()
{
    auto* const installed = async_scheduler::compute_or_null();
    CC_ASSERT(installed != nullptr, "no compute async scheduler installed: install one at startup with "
                                    "cc::scoped_async_homes or cc::install_compute_async_scheduler");
    return *installed;
}

cc::async_scheduler& cc::io_scheduler()
{
    if (auto* const io = async_scheduler::io_or_null())
        return *io;
    return compute_scheduler();
}

void cc::impl::async_drive_until_ready(async_node_base& root)
{
    // Ready first: a resolved node needs no scheduler, and one may already be gone, as during static destruction.
    if (root.is_ready())
        return;
    auto& scheduler = cc::ambient_async_scheduler();

    // Built once for the whole drive: its latch on the root outlives any one park.
    auto* const home = cc::impl::async_tls().home;
    // It drives pumps because this thread asked to block: it is the loop, for as long as the wait lasts.
    auto parker = cc::impl::async_parker(root, home != nullptr && home->is_inside_own_body() ? nullptr : home, true);

    while (!root.is_ready())
    {
        scheduler.participate_until_ready(root);
        if (root.is_ready())
            return;

        // The scheduler ran out of work it could do here, so what is left is somebody else's push.
        // Some of those pushers have no thread to push from, and this blocked thread is the only one there is.
        // The sweep also runs this thread's own home, if it has one, which is how a main thread blocked on a graph
        // still runs the main-homed steps of that graph.
        if (cc::thread_pump_all())
            continue;

#if !CC_HAS_THREADS
        // Nothing else exists to deliver what the root waits on.
        CC_ASSERT(false, "a blocking drive cannot progress: the graph waits on something no scheduler or pump here "
                         "will run");
#endif
        parker.park();
    }
}

bool cc::impl::async_drive_until_ready_for(async_node_base& root, i64 timeout_ms)
{
    // Deliberately NOT participate_until_ready: a pool parks in a slot until the root is ready, which is exactly the wait this overload exists to bound.
    // Stepping instead keeps the deadline honest, and a bound scheduler still runs its own work while we hold the thread.
    auto& scheduler = cc::ambient_async_scheduler();
    auto const deadline = cc::current_time_steady_secs() + timeout_ms / 1000.0;
    if (root.is_ready())
        return true;

    auto* const home = cc::impl::async_tls().home;
    auto parker = cc::impl::async_parker(root, home != nullptr && home->is_inside_own_body() ? nullptr : home, true);

    while (!root.is_ready())
    {
        if (scheduler.try_run_one())
            continue;

        // Same reason as the unbounded drive: a semantic thread with no thread of its own pushes only when swept.
        if (cc::thread_pump_all())
            continue;

        if (cc::current_time_steady_secs() >= deadline)
            return root.is_ready();

        // Bounded by the deadline this overload promises its caller, and otherwise woken like any other park.
        parker.park_for(deadline - cc::current_time_steady_secs());
    }

    return true;
}

bool cc::impl::async_wait_passively(async_node_base& root, double max_secs)
{
    if (root.is_ready())
        return true;
#if CC_HAS_THREADS
    // No home and no pumps: the latch on the root is the only thing that wakes it, so it runs nothing of anyone's.
    auto parker = cc::impl::async_parker(root, nullptr, false);
    auto const deadline = cc::current_time_steady_secs() + max_secs;
    while (!root.is_ready())
    {
        if (max_secs < 0)
        {
            parker.park();
            continue;
        }
        auto const left = deadline - cc::current_time_steady_secs();
        if (left <= 0)
            return root.is_ready();
        parker.park_for(left);
    }
    return true;
#else
    CC_ASSERT(max_secs >= 0, "an unbounded passive wait cannot end without threads: nothing else could finish the "
                             "node");
    return false;
#endif
}

cc::async_scheduler& cc::ambient_async_scheduler()
{
    if (auto* const bound = async_scheduler::current_or_null())
        return *bound;

    auto* const installed = async_scheduler::compute_or_null();
    CC_ASSERT(installed != nullptr, "no ambient async scheduler: install one at startup with "
                                    "cc::install_compute_async_scheduler (an app), or let nexus install the run's "
                                    "own (a test declaring nx::no_scheduler has opted out of it)");
    return *installed;
}

// ============================================================================
// async_node_base — state transitions
// ============================================================================

void cc::async_node_base::schedule()
{
    // The lock is taken by hand rather than by lock_scope, so the homed tail can release it before submitting without the unhomed path carrying a branch after the unlock.
    // Nothing between lock and unlock throws.
    spin_lock();
    auto const w = _state_and_ops.load(cc::memory_order_relaxed);
    auto const s = async_node_state((w & state_mask) >> state_shift);

    // terminal, already runnable, or a manual node (only external completion makes those ready)
    if (is_ready_state(s) || s == async_node_state::scheduled || s == async_node_state::external_pending)
    {
        spin_unlock();
        return;
    }

    if (s == async_node_state::running)
    {
        // a second poller must never run this node: record a re-poll request; the active poller reconciles
        // at its next park point instead of parking.
        set_wake();
        spin_unlock();
        return;
    }

    // Ambient write site 1 of 3: a COLD node is being handed to a queue, so it takes the context of whoever hands it over.
    // Deliberately not the `blocked` case, which is a wake — see the ambient section in libs/base/clean-core/docs/systems/async.md.
    if (s == async_node_state::cold)
        impl::async_ambient_store(ambient(), impl::async_tls().ambient);

    // A homed node routes home, never to whichever thread happens to wake it.
    if ((w & homed_bit) != 0) [[unlikely]]
    {
        submit_home_and_unlock();
        return;
    }

    // cold or blocked -> make runnable (we route exactly once, below, after releasing the lock)
    store_state(async_node_state::scheduled);
    spin_unlock();
    route_after_schedule();
}

CC_COLD_FUNC void cc::async_node_base::submit_home_and_unlock()
{
    // Held lock, homed node, cold / blocked / running: the frame slot still holds the word.
    auto* const home = impl::async_home_of(home_word());
    store_state_clear_wake(async_node_state::scheduled);
    spin_unlock();
    home->submit(async_node_ptr::from_alive(this)); // strong > 0: our caller holds a handle
}

void cc::async_node_base::release_home()
{
    impl::async_home_of(home_word())->_homed_nodes.fetch_sub(1, cc::memory_order_relaxed);
}

void cc::async_node_base::schedule_on(async_scheduler& target)
{
    async_scheduler* destination = nullptr;
    {
        lock_scope g(this);
        auto const w = _state_and_ops.load(cc::memory_order_relaxed);
        auto const s = async_node_state((w & state_mask) >> state_shift);

        if (is_ready_state(s) || s == async_node_state::scheduled || s == async_node_state::external_pending)
            return; // terminal, already runnable elsewhere, or a manual node

        if (s == async_node_state::running)
        {
            set_wake();
            return;
        }

        if (s == async_node_state::cold) // see schedule(): the same write site, on the explicit-target path
            impl::async_ambient_store(ambient(), impl::async_tls().ambient);

        // A home beats an explicit target: asking a pool to drive a homed root means waiting for its home.
        destination = (w & homed_bit) != 0 ? impl::async_home_of(home_word()) : &target;

        store_state(async_node_state::scheduled);
    }

    if (destination != nullptr)
        destination->submit(async_node_ptr::from_alive(this)); // strong > 0: our caller holds a handle
}

void cc::async_node_base::route_after_schedule()
{
    // State is `scheduled` and nobody else will enqueue it, since schedule() is idempotent on `scheduled`.
    // So we route exactly once: the current worker (hot) if a scope is active here, else the installed compute scheduler.
    // The compute fallback is thread-independent, which is what makes cross-thread wakeups correct.
    auto self = async_node_ptr::from_alive(this); // strong > 0 throughout scheduling (our caller holds a handle)
    if (auto* sched = async_scheduler::current_or_null())
    {
        sched->enqueue(cc::move(self));
        return;
    }

    if (auto* d = async_scheduler::compute_or_null())
    {
        d->submit(cc::move(self));
        return;
    }

    CC_ASSERT(false, "no scheduler to route an async: install a compute async scheduler or drive it inside an "
                     "async_worker_scope");
}

u64 cc::async_node_base::try_begin_running()
{
    lock_scope g(this);
    auto const w = _state_and_ops.load(cc::memory_order_relaxed);
    auto const s = async_node_state((w & state_mask) >> state_shift);

    // another poller owns it, it is terminal, or it awaits external completion -> not runnable here
    if (is_ready_state(s) || s == async_node_state::running || s == async_node_state::external_pending)
        return 0;

    auto run = u64(1);
    if ((w & homed_bit) != 0) [[unlikely]]
    {
        // A homed node runs only where its home is bound; anywhere else it is left for whoever routes it home.
        run = home_word();
        if (auto* const home = impl::async_home_of(run); async_scheduler::current_or_null() != home && !home->runs_here())
            return 0;
    }

    store_state_clear_wake(async_node_state::running); // start fresh; any wake during this run re-sets it
    return run;
}

u64 cc::async_node_base::try_begin_running_as_dep(async_scheduler* required_home)
{
    lock_scope g(this);
    auto const w = _state_and_ops.load(cc::memory_order_relaxed);
    auto const s = async_node_state((w & state_mask) >> state_shift);

    if (is_ready_state(s) || s == async_node_state::running || s == async_node_state::external_pending)
        return 0;

    // Checked under OUR lock, where the word cannot be overwritten by a racing resolution: the driver never reads it.
    if ((w & homed_bit) == 0)
        return 0;
    auto const run = home_word();
    if (impl::async_home_of(run) != required_home)
        return 0;

    store_state_clear_wake(async_node_state::running);
    return run;
}

void cc::async_node_base::reschedule_self()
{
    // yield: the one legitimate self-driven running -> scheduled transition.
    // Bypasses the wake-suppression in schedule(), which would leave a running node un-enqueued.
    // A yield stays on the current, compatible worker, so route_after_schedule takes the local hot path.
    {
        // Checked before the lock, which is taken by hand: an assert that reports and returns must not leave it held.
        // Only the running poller moves a running node's state, and that is this thread.
        CC_ASSERT(load_state(cc::memory_order_acquire) == async_node_state::running, "yield from a non-running node");
        spin_lock();

        // Ambient write site 2 of 3, and the easiest to overlook.
        // A node driven INLINE as someone's dependency was never scheduled, so it carries no context yet; without this it would come back off the queue with none.
        // Unconditional rather than cold-only: we are running, so the installed context IS this node's, and a repeat store writes the same word.
        impl::async_ambient_store(ambient(), impl::async_tls().ambient);

        if (is_homed()) [[unlikely]]
        {
            submit_home_and_unlock(); // a hop rewrote the word just before yielding, so this is the NEW home
            return;
        }

        store_state_clear_wake(async_node_state::scheduled);
        spin_unlock();
    }
    route_after_schedule();
}

// ============================================================================
// async_dep_head — packed not-ready dependency set (see async_node.hh)
// ============================================================================

void cc::impl::async_dep_head::add(async_node_base* dep)
{
    auto const dv = reinterpret_cast<u64>(dep); // 64-aligned: low 6 bits clear, so unsubscribed

    if (_head == 0) // empty -> single (bit0 == 0 => not a list)
    {
        _head = dv;
        return;
    }

    if ((_head & tag_is_list) == 0) // single -> start a list carrying the existing entry
        set_list_head(dep_alloc_node(_head));

    auto* n = dep_alloc_node(dv); // prepend the new dep
    n->_next = list_head();
    set_list_head(n);
}

void cc::impl::async_dep_head::remove_ready_slow()
{
    // empty is handled by the inline remove_ready guard; here _head != 0.
    if ((_head & tag_is_list) == 0)
    {
        auto* dep = reinterpret_cast<async_node_base*>(_head & async_dep_entry::dep_mask);
        if (dep->is_ready())
            _head = 0;
        return;
    }

    async_dep_list_node* prev = nullptr;
    for (auto* n = list_head(); n != nullptr;)
    {
        auto* const next = n->_next;
        auto* dep = reinterpret_cast<async_node_base*>(n->_dep & async_dep_entry::dep_mask);
        if (dep->is_ready())
        {
            if (prev != nullptr)
                prev->_next = next;
            else
                set_list_head(next);
            dep_free_node(n);
        }
        else
            prev = n;
        n = next;
    }
    normalize();
}

void cc::impl::async_dep_head::normalize()
{
    if ((_head & tag_is_list) == 0)
        return; // empty or single already

    auto* h = list_head();
    if (h == nullptr)
        _head = 0;                // list emptied
    else if (h->_next == nullptr) // exactly one left -> collapse to single (carries its subscribed bit)
    {
        _head = h->_dep;
        dep_free_node(h);
    }
}

void cc::impl::async_dep_head::clear()
{
    if ((_head & tag_is_list) != 0)
        for (auto* n = list_head(); n != nullptr;)
        {
            auto* const next = n->_next;
            dep_free_node(n);
            n = next;
        }
    _head = 0;
}

// ============================================================================
// async_cont_head — continuation set (one tagged word: inline dependent | spill list; see async_node.hh)
// ============================================================================

void cc::impl::async_cont_head::spill_inline()
{
    // The inline slot cannot hold a 2nd entry or a latch, so its dependent moves into a cell first.
    // adopt() takes over the weak count we were holding by hand — no inc/dec pair, and the cell owns it from here.
    auto* c = cont_alloc_cell();
    c->_fn = nullptr;
    new (cc::placement_new, &c->_weak) async_node_weak(async_node_weak::adopt(inline_dep()));
    c->_next = nullptr;
    set_list_head(c);
}

void cc::impl::async_cont_head::normalize()
{
    if ((_head & tag_is_list) == 0)
        return; // empty or inline already

    if (list_head() == nullptr)
        _head = 0; // list emptied (remove() can leave a null list head, i.e. the bare tag)
    // NOTE: a 1-entry list is deliberately NOT collapsed back to the inline slot.
    // remove() is rare, unlike async_dep_head's normalize on the poll loop's hot path, and a latch cell cannot live inline at all.
}

void cc::impl::async_cont_head::clear()
{
    // empty is handled by the destructor's inline guard; here _head != 0.
    if ((_head & tag_is_list) == 0)
    {
        release_inline();
    }
    else
    {
        for (auto* c = list_head(); c != nullptr;)
        {
            auto* const next = c->_next;
            cont_free_cell(c);
            c = next;
        }
    }
    _head = 0;
}

void cc::impl::async_cont_head::add(async_node_base* dependent)
{
    if (_head == 0) // empty -> inline (bit0 == 0 => not a list); no allocation for a single dependent
    {
        // dependent is alive (it is polling us); release() hands its weak count to the inline slot
        _head = reinterpret_cast<u64>(async_node_weak::from_alive(dependent).release());
        return;
    }

    if ((_head & tag_is_list) == 0)
        spill_inline(); // 2nd dependent: the inline entry moves into the list first

    auto* c = cont_alloc_cell(); // prepend a weak cell
    c->_fn = nullptr;
    new (cc::placement_new, &c->_weak) async_node_weak(async_node_weak::from_alive(dependent));
    c->_next = list_head();
    set_list_head(c);
}

void cc::impl::async_cont_head::add_latch(void (*fn)(void*), void* ctx)
{
    // latches always live in cells (rare; the pool blocking driver only), so an inline dependent moves first
    if (_head != 0 && (_head & tag_is_list) == 0)
        spill_inline();

    auto* c = cont_alloc_cell();
    c->_fn = fn;
    c->_ctx = ctx;
    c->_next = list_head(); // null in empty mode: _head 0 decodes to a null list head
    set_list_head(c);
}

void cc::impl::async_cont_head::remove(async_node_base* dependent)
{
    // drop the target, and opportunistically prune any dependents that have since expired
    if (_head == 0)
        return;

    // Identity by address and liveness by the strong half, with no strong handle minted.
    // Locking one would make this call the last owner whenever the dependent's other owner drops concurrently, and
    // its teardown would then run here, under the dependency's spinlock.
    if ((_head & tag_is_list) == 0)
    {
        auto w = async_node_weak::adopt(inline_dep()); // borrow our hand-held ref for the liveness test
        if (w.get() == dependent || !w.get()->has_strong_owners())
            _head = 0; // dropped: w's destructor pays the dec_weak
        else
            _head = reinterpret_cast<u64>(w.release()); // kept: hand the ref back to the inline slot
        return;
    }

    async_cont_cell* prev = nullptr;
    for (auto* c = list_head(); c != nullptr;)
    {
        auto* const next = c->_next;
        bool drop = false;
        if (c->_fn == nullptr)
            drop = c->_weak.get() == dependent || !c->_weak.get()->has_strong_owners();
        if (drop)
        {
            if (prev != nullptr)
                prev->_next = next;
            else
                set_list_head(next);
            cont_free_cell(c);
        }
        else
            prev = c;
        c = next;
    }
    normalize(); // set_list_head(nullptr) above leaves the bare tag; this repairs it to empty
}

isize cc::impl::async_cont_head::count() const
{
    if (_head == 0)
        return 0;
    if ((_head & tag_is_list) == 0)
        return 1;

    isize n = 0;
    for (auto* c = list_head(); c != nullptr; c = c->_next)
        if (c->_fn == nullptr)
            ++n;
    return n;
}

void cc::impl::async_cont_head::notify_all()
{
    if (_head == 0)
        return;

    if ((_head & tag_is_list) == 0)
    {
        auto w = async_node_weak::adopt(inline_dep()); // borrowed: handed straight back below
        if (auto const s = w.lock())                   // skips a dependent that is being torn down
            s->schedule();
        _head = reinterpret_cast<u64>(w.release()); // notify_all does not consume — our dtor still owes it
        return;
    }

    for (auto* c = list_head(); c != nullptr; c = c->_next)
    {
        if (c->_fn == nullptr)
        {
            if (auto s = c->_weak.lock())
                s->schedule();
        }
        else
            c->_fn(c->_ctx); // fire the completion latch
    }
}

// ============================================================================
// async_node_base — dependency bookkeeping
// ============================================================================

void cc::async_node_base::drop_ready_pending_deps()
{
    deps().remove_ready();
}

void cc::async_node_base::schedule_pending_deps(async_node_base* except, async_scheduler* offload)
{
    // Only COLD deps: those are the ones nobody has taken responsibility for yet.
    // A dep that is already scheduled or running is accounted for, and one that is `blocked` is parked on its OWN deps.
    // schedule() would drag that back to `scheduled` and re-enqueue it, and it would just re-subscribe and re-park.
    // Down a chain past the inline depth cap, that turns every park into a re-poll storm.
    if (offload != nullptr) [[unlikely]]
    {
        // A home keeping its thread for itself: unhomed deps go to the offload target, homed ones to their homes.
        deps().for_each(
            [except, offload](impl::async_dep_entry e)
            {
                if (e.dep() != except && e.dep()->is_cold())
                    e.dep()->schedule_on(*offload);
            });
        return;
    }
    deps().for_each(
        [except](impl::async_dep_entry e)
        {
            if (e.dep() != except && e.dep()->is_cold())
                e.dep()->schedule();
        });
}

bool cc::async_node_base::try_subscribe(async_node_base* dependent)
{
    lock_scope g(this);
    if (is_ready_state(load_state(cc::memory_order_relaxed)))
        return false;       // already ready under the lock: the dependent must not park on us
    conts().add(dependent); // dependent is alive (it is polling us)
    return true;
}

bool cc::async_node_base::subscribe_to_pending_deps()
{
    // subscribe to each not-ready dep, marking it via the entry's subscribed bit; the first dep found already
    // ready aborts parking (return true) so the poller re-evaluates from scratch.
    return deps().for_each_until(
        [this](impl::async_dep_entry e)
        {
            if (e.dep()->try_subscribe(this))
            {
                e.set_subscribed(true);
                return false; // keep going
            }
            return true; // a dep is already ready: abort parking, re-evaluate from scratch
        });
}

void cc::async_node_base::unsubscribe_all_slow()
{
    // empty deps are handled by the inline unsubscribe_all guard; here the set is non-empty.
    deps().for_each(
        [this](impl::async_dep_entry e)
        {
            if (e.subscribed())
            {
                e.dep()->remove_continuation(this);
                e.set_subscribed(false);
            }
        });
}

CC_COLD_FUNC void cc::async_node_base::abandon_running_deps()
{
    // Scheduled or running, a dep keeps itself alive until it settles, so the weak entry waits for all of it.
    // A parked dep is held elsewhere, or torn down after this node and its own deps judged the same way.
    deps().for_each(
        [](impl::async_dep_entry e)
        {
            auto const ds = e.dep()->load_state(cc::memory_order_acquire);
            if (ds == async_node_state::scheduled || ds == async_node_state::running)
                impl::async_track_abandoned(e.dep());
        });
}

void cc::async_node_base::add_continuation(async_node_base* dependent)
{
    lock_scope g(this);
    CC_ASSERT(!is_ready_state(load_state(cc::memory_order_relaxed)), "add_continuation on a ready node: the "
                                                                     "continuation head has been stolen");
    conts().add(dependent);
}

void cc::async_node_base::remove_continuation(async_node_base* dependent)
{
    lock_scope g(this);
    if (is_ready_state(load_state(cc::memory_order_relaxed)))
        return;                // completed: the continuation head was stolen and its storage may now hold the error
    conts().remove(dependent); // drops the target and prunes any dependents that have since expired
}

// ============================================================================
// async_node_base — completion / teardown
// ============================================================================

cc::async_error cc::impl::async_error_propagate(async_error const& e)
{
    if (e.is_cancelled())
        return async_error::make_cancelled();

    // cc::any_error is move-only and a shared node's error must not be moved out, so each dependent gets a clone.
    // It keeps the root's message, site and context chain: a chain of any length reports the error as it was raised.
    return async_error::make_error(e.underlying().clone());
}

cc::async_error cc::custom::async_error_from_exception_trait<cc::async_error>::make(cc::string_view message)
{
    return async_error::make_error(cc::any_error(cc::string(message)));
}

#ifdef CC_HAS_CPP_EXCEPTIONS
cc::string cc::impl::async_describe_current_exception()
{
    try
    {
        throw; // rethrow the in-flight exception, purely to classify it by type
    }
    catch (std::exception const& e)
    {
        return cc::string("exception escaped an async frame: ") + e.what();
    }
    catch (cc::exception const& e)
    {
        return cc::string("exception escaped an async frame: ") + e.message();
    }
    catch (...)
    {
        return cc::string("a non-std::exception value escaped an async frame");
    }
}
#endif

bool cc::async_node_base::install_completion_hook_or_ready(void (*fn)(void*), void* ctx)
{
    lock_scope g(this);
    if (is_ready_state(load_state(cc::memory_order_relaxed)))
        return true; // already done: caller must not wait
    conts().add_latch(fn, ctx);
    return false;
}

namespace
{
// A teardown that drops the last reference to another node queues it here instead of tearing it down inside its own.
// A parked frame holds the node it awaits, so a chain of parked coroutines would otherwise tear down as one recursion per link.
// The outermost teardown on the thread drains the queue before it returns, so a drop still finishes everything it releases.
thread_local bool t_tearing_down = false;
thread_local cc::vector<cc::async_node_base*> t_teardown_queue;
} // namespace

bool cc::async_node_base::destroy_payload()
{
    // The homed test rides on the word teardown reads anyway.
    auto const w = _state_and_ops.load(cc::memory_order_relaxed);
    auto const s = async_node_state((w & state_mask) >> state_shift);
    if ((w & homed_bit) != 0) [[unlikely]]
        return teardown_payload_or_defer(s);

    if (t_tearing_down)
    {
        // Queued, the queue owns the strong owners' collective weak count, as a home does for a deferred teardown.
        // The sole-owner fast path leaves the counts reading (1,1); nothing can race the store, as there.
        if ((_counts.load(cc::memory_order_acquire) >> 32) != 0)
            _counts.store(cc::fused_refcount::weak_unit, cc::memory_order_relaxed);
        t_teardown_queue.push_back(this);
        return true;
    }

    t_tearing_down = true;
    teardown_payload_as(s);
    while (!t_teardown_queue.empty())
        impl::async_run_deferred_teardown(t_teardown_queue.pop_back()); // may queue more
    t_tearing_down = false;
    return false;
}

void cc::async_node_base::teardown_payload()
{
    teardown_payload_as(load_state(cc::memory_order_relaxed));
}

CC_FORCE_INLINE void cc::async_node_base::teardown_payload_as(async_node_state const s)
{
    // Strong-0 teardown, so nothing races us.
    // If ready, the unresolved arm is already gone and the payload holds the resolved value/error, so destroy that, typed, via the ops table.
    // Otherwise the arm is live: unsubscribe, since the frame still pins the deps, then destroy the whole arm of frame + deps + conts.
    // The intrusive counts and _ops stay alive for outstanding weak refs; free_storage reclaims the raw node later.
    if (s == async_node_state::ready_value)
    {
        if (auto const f = ops()->teardown_value) // null for a trivially-destructible value type
            f(this);                              // destroy the resolved value at payload offset 0
    }
    else if (s == async_node_state::ready_error)
    {
        if (auto const f = ops()->teardown_error) // null for a trivially-destructible error type
            f(this);                              // destroy the resolved error at payload offset 0
    }
    else
    {
        // Strong-0, so nothing races the read: a never-resolved homed node stops counting against its home.
        auto* const home
            = (s != async_node_state::external_pending && is_homed()) ? impl::async_home_of(home_word()) : nullptr;
        // A parked node's deps outlive it, and one still running is then awaited by nobody.
        if (s == async_node_state::blocked && !deps().empty()) [[unlikely]]
            abandon_running_deps();
        unsubscribe_all();
        destroy_frame();                  // a never-resolved frame (dropped cold, or parked) — a plain ~F, so
                                          // no re-entrancy contract applies here; it just releases its captures
        unresolved().~async_unresolved(); // deps + conts
        if (home != nullptr)
            home->_homed_nodes.fetch_sub(1, cc::memory_order_relaxed);

        // Last, and released: a weak holder that reads it sees everything the teardown dropped (async_teardown_unfinished).
        // Only this branch writes it, so a node that resolved pays nothing; the ops bits free_storage reads stay as they are.
        auto const w = _state_and_ops.load(cc::memory_order_relaxed);
        _state_and_ops.store((w & ~state_mask) | (u64(async_node_state::torn_down) << state_shift),
                             cc::memory_order_release);
    }
}

bool cc::impl::async_teardown_unfinished(async_node_weak const& node)
{
    auto const* const n = node.get();
    if (n == nullptr)
        return false;
    // A weak ref keeps the control word alive through teardown, which is what makes this read sound.
    auto const s = n->load_state(cc::memory_order_acquire);
    return !async_node_base::is_ready_state(s) && s != async_node_state::torn_down;
}

CC_COLD_FUNC bool cc::async_node_base::teardown_payload_or_defer(async_node_state const s)
{
    auto const deferrable = (s == async_node_state::cold || s == async_node_state::blocked)
                         && ops()->frame_destroy != nullptr
                         && impl::async_home_options_of(home_word()).teardown == async_teardown::at_home;
    if (deferrable)
    {
        // The sole-owner fast path leaves the counts reading (1,1) through teardown.
        // Deferring outlives this call, so make them say what is true — no strong owner, and the one collective weak
        // count the home is about to own — before anyone else can look.
        // Nobody can race this store: reading (1,1) proved there is no other reference to race with.
        if ((_counts.load(cc::memory_order_acquire) >> 32) != 0)
            _counts.store(cc::fused_refcount::weak_unit, cc::memory_order_relaxed);

        if (impl::async_home_of(home_word())->try_defer_teardown(this))
            return true;
    }

    teardown_payload_as(s);
    return false;
}

void cc::impl::async_run_deferred_teardown(async_node_base* node)
{
    node->teardown_payload();
    auto const collective = async_node_weak::adopt(node); // dropping it frees the node if nothing else holds a weak count
}

// ============================================================================
// async_node_base — the poll loop (never blocks)
// ============================================================================

cc::async_step_status cc::async_node_base::invoke_frame_step(async_context_base& ctx)
{
    CC_ASSERT(ops()->frame_invoke != nullptr, "polled a node without a compute frame");
#ifdef CC_HAS_CPP_EXCEPTIONS
    try
    {
        return ops()->frame_invoke(frame_storage(), ctx);
    }
    catch (...)
    {
        // The frame threw AFTER resolving, which resolve's `delete this;` rule already forbids in its milder form.
        // The frame is destroyed and the node may be freed outright, so nothing here may touch it — not even ops().
        // The exception is dropped; produced_error only tells poll() to return without looking at us.
        if (ctx.step_resolved())
        {
            CC_ASSERT(false, "an async frame threw AFTER resolving — resolve is terminal, so the exception is dropped");
            return async_step_status::produced_error;
        }

        // No lock is held across the frame, and the node is still `running`, so this is the identical transition resolve_to_error would have made from inside it.
        // `this` may be freed the moment it returns.
        if (auto const resolve_exception = ops()->frame_resolve_exception)
        {
            resolve_exception(this);
            return async_step_status::produced_error;
        }

        CC_ASSERT(false, "an async frame threw, but its error type cannot represent an exception — specialize "
                         "cc::custom::async_error_from_exception_trait<E>, or catch inside the frame");
        throw; // nothing can fail the node, so leave the pre-existing behaviour rather than corrupt its state
    }
#else
    return ops()->frame_invoke(frame_storage(), ctx);
#endif
}

void cc::async_node_base::poll()
{
    auto const run = try_begin_running();
    if (run == 0)
        return; // another poller owns it, it is terminal, a manual node awaiting external completion, or homed elsewhere
    poll_running(run);
}

void cc::async_node_base::poll_as_dep(async_scheduler& required_home)
{
    auto const run = try_begin_running_as_dep(&required_home);
    if (run == 0)
        return;
    poll_running(run);
}

namespace
{
/// The same-home-only restriction a homed driver's word asks for, if any, and where its refused dependencies go instead.
CC_COLD_FUNC CC_DONT_INLINE void resolve_inline_policy(u64 const run,
                                                       cc::async_scheduler*& same_home_only,
                                                       cc::async_scheduler*& offload)
{
    auto* const home = cc::impl::async_home_of(run);
    auto policy = cc::impl::async_home_options_of(run).inline_deps;
    if (policy == cc::async_inline_deps::home_default)
        policy = home->default_inline_deps;
    if (policy != cc::async_inline_deps::same_home_only)
        return;

    same_home_only = home;
    offload = cc::async_scheduler::compute_or_null();
    if (offload == home)
        offload = nullptr; // homed to compute itself: plain scheduling already lands there
}
} // namespace

// Force-inlined into both callers, so an unhomed poll() pays no extra call for the split.
CC_FORCE_INLINE void cc::async_node_base::poll_running(u64 const run)
{
    unsubscribe_all(); // re-evaluate dependencies from scratch this turn


    // Install this node's ambient context, if it has one, for the whole poll — the frame, anything it calls, and any node it spawns.
    //
    // Read it into a LOCAL now, while the arm is guaranteed alive.
    // A frame resolves re-entrantly, so by the time the invoke returns the arm is gone and `ambient()` would read the value built over it; `this` may be freed outright.
    // ambient_scope therefore restores from its own stack copy and never touches the node again.
    //
    // A node with no token falls straight through and inherits the driver's context.
    // That is the eager depth-first drive: a dependency polled inline belongs to the subtree driving it, and a 512-node chain pays ONE install rather than 512.
    void* const installed = ambient();
    impl::async_ambient_poll_scope const ambient_scope(installed);

    async_context_base ctx;
    ctx.current = this;
    ctx.scheduler = async_scheduler::current_or_null();

    for (;;)
    {
        drop_ready_pending_deps();

        if (!deps().empty())
        {
            // A homed node whose policy keeps its home's thread for itself drives only same-home dependencies inline.
            // Everything else goes to compute, and this node parks rather than running foreign work on its home.
            // Resolved here, on the dependency branch, from the word try_begin_running handed back: a leaf never looks.
            async_scheduler* same_home_only = nullptr;
            async_scheduler* offload = nullptr;
            if (run != 1) [[unlikely]]
                resolve_inline_policy(run, same_home_only, offload);

            // Eager depth-first drive: rather than parking, satisfy one dependency right here by driving it
            // inline on this stack -- better locality, no scheduler round-trip, no wakeup.
            // We fall back to subscribe+park only when the picked dep cannot be completed inline, or the depth cap is hit.
            // Inline-impossible means a manual/push node, one already running on another worker, or one whose own deps aren't ready.
            // Subscription is therefore the exception, not the rule.
            if (cc::impl::async_tls().inline_depth < async_max_inline_depth)
            {
                async_node_base* const pick = deps().first(); // non-null: deps() is not empty

                // Publish all-but-one: `pick` runs here, so enqueuing it would only churn.
                // It would be popped later as a ready no-op, and until then the queue's strong ref pins it alive.
                // The siblings are worth publishing only if someone could actually steal them, so a
                // singlethreaded scheduler publishes nothing and drives the whole graph on this stack.
                if (ctx.scheduler != nullptr && ctx.scheduler->has_steal_capable_peers)
                    schedule_pending_deps(pick, offload);

                {
                    inline_depth_guard const ds;
                    if (same_home_only != nullptr) [[unlikely]]
                        pick->poll_as_dep(*same_home_only);
                    else
                        pick->poll();
                }
                if (pick->is_ready())
                    continue; // progress: drop the finished dep and re-evaluate (drives siblings left-to-right)
                // pick could not be completed inline -> fall through to subscribe + park on the not-ready set
            }

            // About to park, so nothing on this stack will drive them.
            // Every remaining dep must be made runnable here, or nobody ever wakes us -- require() deliberately
            // does not, and the depth-cap path above skips the inline drive entirely.
            schedule_pending_deps(nullptr, offload);

            // Install wakeup continuations late, then decide whether to park.
            bool const found_ready = subscribe_to_pending_deps();

            bool parked = false;
            if (!found_ready)
            {
                lock_scope g(this);
                if (wake_pending())
                    clear_wake(); // a dependency woke us mid-subscribe: don't park, re-evaluate
                else
                {
                    // Ambient write site 3 of 3: we are about to leave this stack, and whoever re-polls us must resume under the context we suspended in.
                    //
                    // The LIVE thread ambient rather than `installed`, which is what this poll STARTED under.
                    // A body that opened an ambient scope of its own — CC_RECORD_ASYNC_SCOPE inside a coroutine — is
                    // suspending under that scope, and resuming under the entry context instead would leave its guard
                    // popping a link the thread no longer has installed.
                    // Where the body opened none the two are the same word, and async_ambient_store early-outs on that.
                    impl::async_ambient_store(ambient(), impl::async_tls().ambient);

                    store_state(async_node_state::blocked);
                    parked = true;
                }
            }

            if (parked)
                return; // continuations installed; a completing dependency will schedule us

            // a dep became ready, or a wake raced in during subscription: unwind and re-evaluate.
            // This is the block-vs-wake race, and it cannot lose the wakeup.
            unsubscribe_all();
            continue;
        }

        // Run the compute step with the frame in place -- it is never moved, so parking is free and a stateful (mutable) closure picks up where it left off.
        // If it resolves, with a value OR an error, it has already destroyed itself: finish_value / finish_error builds the result over the frame's own slot.
        // A frame that throws instead is failed on its error channel by invoke_frame_step, so it too arrives here as produced_error.
        switch (invoke_frame_step(ctx))
        {
        case async_step_status::produced_value:
        case async_step_status::produced_error:
            return; // resolve_to_value/error already completed the node in place + woke dependents
        case async_step_status::waiting:
            continue; // frame added deps / asked to wait — normalize and poll them now
        case async_step_status::yield:
            reschedule_self();
            return;
        }
    }
}

// ============================================================================
// async_node_base — homes
// ============================================================================

cc::async_scheduler* cc::async_node_base::home_or_null()
{
    lock_scope g(this);
    auto const w = _state_and_ops.load(cc::memory_order_relaxed);
    if ((w & homed_bit) == 0 || is_ready_state(async_node_state((w & state_mask) >> state_shift)))
        return nullptr;
    return impl::async_home_of(home_word());
}

bool cc::async_node_base::rehome(async_scheduler& home, async_home_options options)
{
    async_scheduler* previous = nullptr;
    {
        lock_scope g(this);
        auto const w = _state_and_ops.load(cc::memory_order_relaxed);
        CC_ASSERT(async_node_state((w & state_mask) >> state_shift) == async_node_state::running,
                  "rehome is for a node's own running frame");
        if ((w & homed_bit) != 0)
            previous = impl::async_home_of(home_word());
        home_word() = impl::async_make_home_word(&home, options);
        _state_and_ops.store(w | homed_bit, cc::memory_order_release);
    }

    if (previous == &home)
        return true;
    home._homed_nodes.fetch_add(1, cc::memory_order_relaxed);
    if (previous != nullptr)
        previous->_homed_nodes.fetch_sub(1, cc::memory_order_relaxed);
    return false;
}

bool cc::async_node_base::try_home_cold(async_scheduler& home, async_home_options options)
{
    async_scheduler* previous = nullptr;
    {
        lock_scope g(this);
        auto const w = _state_and_ops.load(cc::memory_order_relaxed);
        if (async_node_state((w & state_mask) >> state_shift) != async_node_state::cold || !ops()->frame_has_home_word)
            return false;
        if ((w & homed_bit) != 0)
            previous = impl::async_home_of(home_word());
        home_word() = impl::async_make_home_word(&home, options);
        _state_and_ops.store(w | homed_bit, cc::memory_order_release);
    }

    if (previous != &home)
    {
        home._homed_nodes.fetch_add(1, cc::memory_order_relaxed);
        if (previous != nullptr)
            previous->_homed_nodes.fetch_sub(1, cc::memory_order_relaxed);
    }
    return true;
}

void cc::async_node_base::set_home_options(async_home_options options)
{
    lock_scope g(this);
    auto const w = _state_and_ops.load(cc::memory_order_relaxed);
    CC_ASSERT((w & homed_bit) != 0, "set_home_options on a node that has no home — hop to one first");
    CC_ASSERT(async_node_state((w & state_mask) >> state_shift) == async_node_state::running,
              "set_home_options is for a node's own running frame");
    home_word() = impl::async_make_home_word(impl::async_home_of(home_word()), options);
}
