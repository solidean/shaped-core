# cc::async — a value/dataflow async system

`cc::async<T, E = async_error>` is a low-overhead async for **compute-heavy dependency graphs**.
The model is values and dataflow transformations, not futures/promises or callback chains.
It is the CPU fan-out "task system" that `cc::threaded_actor` defers to.
`E` is the failure-channel type, defaulting to `async_error` — a move-only wrapper over `cc::any_error`; any type works (an enum, a small struct, …).

Headers: [`async.hh`](../../src/clean-core/thread/async.hh) (public, templated) and [`async_node.hh`](../../src/clean-core/thread/async_node.hh) (untemplated core + scheduler seam).
[`async_coroutine.hh`](../../src/clean-core/thread/async_coroutine.hh) is the opt-in `co_await` layer over them — see [co_await / co_return](#co_await--co_return).
**Incubator-stage** API — expect it to grow and change.

## Model

An `async<T, E>` is an eventual `result<T, E>` produced by a **compute frame**: a callable or state machine polled through an `async_context<T, E>`.
Failure and cancellation are **values** — the default `async_error` carries both — not exceptions or out-of-band control flow.
An exception that escapes a frame is *converted* into one of those values rather than propagating.
So a node is a value/error machine from the outside, whatever runs inside it — see [Exceptions escaping a frame](#exceptions-escaping-a-frame).

```cpp
auto a = cc::make_async_scheduled<int>([](cc::async_context<int>&) { return 40; });
auto b = cc::make_async_lazy([](int x) { return x + 2; }, a);   // b depends on a; f gets a plain int
int v = cc::async_blocking_get(b);   // drives the graph on the ambient scheduler -> 42
```

The handle:

* **`shared_async<T, E>` = `cc::shared_ptr<async<T, E>>`** — the normal, composable handle: 8 B, an intrusive refcount over one slab node.
  Many dependents may observe it.
  `async<T, E>` itself is non-copyable and immovable — you copy the handle, never the node.
* **`shared_async<T const, E>`** — the same node, read-only: it can be read, required and driven, but never pushed to, taken from or edited.
  A `shared_async<T, E>` converts to it implicitly, and never back.

### `async<T const, E>` — the read-only view

`async<T const, E>` is a **base class** of `async<T, E>`, not a second kind of node.

That is what makes it free.
The conversion is `cc::shared_ptr`'s ordinary derived-to-base one, the storage is the same object, and there is one payload layout, one ops descriptor and one size class.
So a view costs no allocation, no indirection and no bytes.
It also keeps deduction working, because `shared_async<X const>` *is* `shared_ptr<async<X const, E>, traits>`.
Every `template <class U, class Ue> f(shared_async<U, Ue> const&)` still deduces, seeing `U = X const`.

A view is never created, only converted to — the factories and both coroutine return types reject a const `T` by name.
Read-only means the **payload**: `schedule()`, `poll()` and the continuation hooks stay available, because a view holder still has to be able to require and drive the node it is waiting on.

### The raw compute frame

A frame is a callable `async_step_status(async_context<T, E>&)`: it resolves its outcome **through** the typed context and returns a status.
It may be a hand-written state machine that adds dependencies as it runs:

```cpp
auto a = cc::make_async_lazy<int>(
    [step = 0, child = cc::shared_async<int>()](cc::async_context<int>& actx) mutable -> cc::async_step_status
    {
        switch (step++)
        {
        case 0:
            child = cc::make_async_lazy([] { return 10; }); // a dependency created on the fly
            actx.require(child);
            return actx.wait_for_dependencies();
        default:
            return actx.resolve_to_value(child->value() + 5); // or actx.success(...)
        }
    });
```

A raw frame returns a status, not a value, so its node must give `T` explicitly: `make_async_lazy<int>(...)`.
A plain value-returning frame (`[](int x){ return x + 1; }`) deduces `T` context-free.
A value frame that *also* takes a context must give `T` explicitly.

`async_context<T, E>` gives a frame:

* `require(dep) -> bool` — true if `dep` is already ready, so read its value now; otherwise it records `dep` as pending and returns false.
  **It neither subscribes nor schedules** — the poll loop owns both, see [publish all-but-one](#publish-all-but-one).
  `dep` may be a `shared_async` created earlier or one the frame builds on the fly (dynamic dependencies) — capture it so it stays alive.
* resolve the result — `resolve_to_value(v)` / `resolve_to_error(e)`, aliased `success(v)` / `error(...)`, plus `wait_for_dependencies()` and `yield()`.
  Each returns the matching status, so the shape is `return actx.xxx(...)`.
  For the default `E`, `error(any_error)` wraps.
  Both resolves complete the node **in place** as the frame runs, and take their argument **by value** — anything convertible to `T` / `E` works, converted at the call site.
* **emplace resolves** — `resolve_to_value_emplace(args...)` / `resolve_to_error_emplace(args...)` build the payload **in place** from `args`, never moved, so an **immovable `T`** works.
  The by-value `resolve_to_value` requires `T` to be nothrow-move-constructible; the emplace form does not.
  `args` are forwarded by reference into the payload slot, and resolving destroys the frame first.
  So they **must not reference the frame's own captures** — nor anything only those captures keep alive, such as a dependency's value.
  The by-value resolves have no such caveat.

A frame is **re-entrant**: one that waits is re-polled once its dependencies are ready.
A two-phase frame (register deps → `wait`, then compute) therefore runs twice.
Its state persists across polls untouched — the frame is never moved, so a `mutable` closure picks up where it left off.

**Resolving is terminal, in the `delete this;` sense.**
The frame lives inline in the node and the value is built over its slot, so a resolve destroys the closure *while it is still running*, then builds the result there.

> **A frame must not touch its captures, or the context, after calling a `resolve_*` action.**
> `return actx.success(v);` is the shape — a tail resolve touches nothing afterwards.

The resolve's *arguments* are fine: they are evaluated before the call, and the by-value resolves copy into a stack temporary first.
Resolving twice trips an assert.

### Composition without hand-writing a frame

Most compositions don't need a raw frame.
`make_async_lazy` / `make_async_scheduled` are **variadic in their dependencies**: extra arguments are `shared_async`s, awaited and **unwrapped** to plain values before `f` runs.
Errors short-circuit — the first failed dependency propagates and `f` is skipped.
`f` may take a leading `async_context&` or omit it entirely; the wrapper adapts either way.

```cpp
auto a = cc::make_async_scheduled<int>(/* ... */);
auto b = cc::make_async_scheduled<int>(/* ... */);
auto c = cc::make_async_lazy([](int x, int y) { return x + y; }, a, b);   // c waits for a,b; f gets plain ints
auto d = cc::make_async_lazy([] { return 7; });                          // no deps, no context
```

The single-dependency transform is just the one-argument form, `make_async_lazy(f, dep)` / `make_async_scheduled(f, dep)`.
There is deliberately no plain `map` that hides which of the two you get.
Plain non-async arguments in the variadic dependency form are not wired up yet.

## Polling never blocks

`poll()` drives a node forward until it completes, fails as a value, or **parks** on not-ready dependencies.
It never blocks a thread.

The loop drops ready deps; if any remain, it **drives one inline, depth-first** — descending into that dependency's own `poll()` on the current stack — and re-evaluates.
A cold node polls fine, which is what lets `require()` stay out of scheduling.
Only when a dependency cannot be completed inline does it schedule the remaining deps, install wakeup continuations and park.
Three things cause that: a manual/push node, one already running on another worker, or the depth cap.
Otherwise it runs a compute step, and on completion publishes the result and wakes dependents.

**Execution order among a node's dependencies is unspecified** — only the resulting *values* are guaranteed.
The native stack is bounded by the depth cap, not by graph depth: past the cap the loop parks instead of recursing.

State word (atomic, CAS transitions): `cold → scheduled → running → blocked → ready`, plus `external_pending` for manual/promise nodes.
Transitions are **lost-wakeup-free**: a dependency completing and scheduling a node cannot be erased by that node parking itself.

**Subscriptions are the exception, not the rule.**
Adding a dependency does not subscribe, and the depth-first drive completes most dependencies inline without ever parking.
A node installs wakeup continuations only when it actually has to park, and detaches them on completion.
Many dependents are allowed; a single dependent fits the node's inline buffer, so it costs no allocation.

## Lifetime rules

* **Frame captures own what the computation needs later**, including the `shared_async` dependencies it observes.
  A dependency the frame builds on the fly must be captured, or nothing keeps it alive.
  The pending-dependency list owns **nothing** — it only tracks not-ready deps for scheduling.
* Each node is heap-owned via `cc::shared_ptr` (8 B, intrusive — see the node layout below), and `schedule()` enqueues a `shared_ptr`.
  A queued node therefore can never be destroyed out from under the scheduler, which is what lets a required dependency be freely scheduled — and later stolen — while its dependents hold it alive.

## Errors

Two layers, two contracts:

* **The `make_async_*` sugar auto-propagates.** A dependency that completed with an error completes the dependent with that error, and `f` never runs.
  The sugar assumes a **single failure type `E`** across the graph: a propagated error must be constructible into the dependent's `E`.
  `async_error` also carries cancellation.
* **A raw compute frame does NOT auto-propagate — the frame decides.**
  A dependency that resolved to an error still counts as *ready*, so the frame is re-run.
  It must check `dep->try_error()` itself and choose to propagate, transform or ignore:

  ```cpp
  if (!ctx.require(dep)) return ctx.wait_for_dependencies();
  if (auto const* e = dep->try_error()) return ctx.resolve_to_error(/* map *e to this node's E */);
  return ctx.resolve_to_value(*dep->try_value());
  ```

**Propagation strategy (`impl::async_error_propagate`).** A shared node's `any_error` must never be moved out, so copying an error out of one uses a per-`E` hook.
A copyable custom `E` is **copied**; the default move-only `async_error` is **re-materialized from its message**, which does not preserve the context chain.
Heterogeneous-`E` propagation is not wired into the sugar — bridge it by hand in a raw frame.

### Exceptions escaping a frame

**A frame that throws instead of resolving fails its own node on `E`.**
`poll()` catches it, and the node reaches `ready_error` through the same transition `resolve_to_error` would have made.
The frame is destroyed, its captures released, dependents woken, dependencies unsubscribed.
The error's kind is always `error`, never `cancelled` — cancellation is a deliberate cooperative outcome, an exception is a failure.

Containment is not politeness.
Left to escape, the exception would leave the node `running` forever, parking every dependent permanently, and would unwind out of a pool worker's thread function straight into `std::terminate`.

The default `async_error` carries the message: a `std::exception`'s `what()`, a `cc::exception`'s `message()`, or a fixed text for anything else.
A custom `E` opts in by specializing the trait, and one that does not is a **runtime** diagnostic — an assert, then the pre-existing rethrow — never a compile error:

```cpp
template <>
struct cc::custom::async_error_from_exception_trait<my_err>
{
    static my_err make(cc::string_view message) { return my_err{cc::string(message)}; }
};
```

Two corollaries of the terminal-resolve rule above:

* **A frame must not throw after resolving.** The frame is gone and the node may already be freed, so there is nothing left to fail; the exception is dropped, with an assert.
* Throwing is a *legal* way to fail, not the cheap one — it costs an unwind plus a message allocation, against an in-place construct for `resolve_to_error`.

Not covered: an allocation failure inside the poll machinery itself, and, on MSVC, SEH faults such as an access violation.
The handler is C++ EH only, which is what keeps a hardware fault from being swallowed as an error value.

## Driving (the scheduler seam)

**You never block on an async — a scheduler makes progress on it**, and blocking is a convenience over that.
The graph is **decoupled from any executor**: a worker binds a scheduler to its thread with `async_worker_scope`, and nodes reach it via `async_scheduler::current()`.

**Touching the async system requires an ambient scheduler**, and it is an error to do so without one.
The ambient scheduler is the one bound to this thread, or else the installed compute scheduler:

```cpp
cc::scoped_async_homes const homes({.compute_workers = 7, .io_workers = 8}); // an application does this once, early
```

An application installs one at startup, and a nexus run installs one per phase — a test or example opts out with `nx::no_scheduler`, and then owns the decision itself.

**cc names the places work runs, and the application sizes them.**
`cc::compute_scheduler()` is the installed compute pool; `cc::io_scheduler()` is the installed io pool, or compute when there is none.
A library never creates a compute or io pool of its own: several libraries each sizing a pool to the machine oversubscribe it, and a shared vocabulary is what prevents that.
`cc::scoped_async_homes` owns and installs both; `scoped_compute_async_scheduler` and `scoped_io_async_scheduler` install a pool the caller already owns.
`cc::ambient_async_scheduler()` is the lookup, and it asserts rather than falling back, so "nobody installed one" is reported where it happens instead of surfacing as a graph that never runs.

There are two general-purpose schedulers, and they present the same surface — a thread home, [Homes](#homes), is the third:

| | drives | publishes work | use |
|---|---|---|---|
| `singlethreaded_scheduler` | inline, on the calling thread | never | tests, debug, deterministic runs |
| `async_thread_pool` | worker threads **plus the calling thread** | yes | real concurrent work |

```cpp
cc::singlethreaded_scheduler sched;       // installed as ambient: every graph runs inline, in order
cc::async_thread_pool pool;               // defaults to hardware concurrency - 1 (the driving thread is the other)
int v = cc::async_blocking_get(root);     // drives on whichever of them is ambient
```

Driving on a pool does not hand the graph over and park.
The calling thread borrows a pool slot and runs the graph itself, stealing like any worker, and parks only once nothing is left for it.
A graph that never forks therefore costs tens of nanoseconds rather than a cross-thread round trip, and a large one still spreads across the pool — the caller's deque is stealable like any other.
That is why the default worker count is one *fewer* than the hardware concurrency, and why a 1-worker pool still publishes work: its caller is a second participant.

`singlethreaded_scheduler` is single-threaded **by construction, not by circumstance**.
It has no peers, so it never publishes work and a graph's nodes cannot run concurrently however many cores sit idle.
That is what makes the whole system testable without threads: install one as the ambient scheduler (`nx::singlethreaded` in a test) and every graph runs inline on the driving thread, in order.

`async_no_worker_scope` is the other direction: for its lifetime the calling thread has **no** scheduler bound.
That is an ordinary state — a foreign thread has never had one — and the scope only makes it reachable from inside a worker.

It is what a host driving foreign code inside its own graph needs.
Left bound, a node that code schedules lands in the *host's* queue and is run later, outside the lifetime of everything its frame captured.
Nexus unbinds around every test body for exactly that reason ([parallel-execution](../../../nexus/docs/parallel-execution.md)).
A node created inside the scope still routes to the installed compute scheduler, exactly as it would on a thread that never had a scheduler.

### Blocking on a graph

The free functions drive `root` on the **ambient** scheduler and return once it is ready — value or error, never still pending:

```cpp
int v = cc::async_blocking_get(root);                                   // asserts on error/cancel
cc::result<int, cc::async_error> r = cc::try_async_blocking_get(root);  // fallible
```

There is no "not yet" outcome to handle: whatever the ambient scheduler cannot finish itself, these wait for.
A node awaiting a push that never comes therefore hangs rather than reporting no-progress, which is the honest failure —
`cc::try_async_blocking_get_for(root, timeout_ms)` is the way out for a caller that cannot afford it, and the one place `cc::optional` survives.

Every one of these drives, so the blocked thread runs other work while it waits.
A caller that must not, because it holds a lock or a reference that other work could invalidate, waits passively instead:
`cc::async_wait_passively_for(root, max_secs)` parks on the node's completion, runs no scheduler step, pump or home, and returns whether the node is ready.
`cc::async_wait_passively(root)` is the same with no bound.
It only ever sees a node another thread finishes, so without threads the bounded form reports what is ready already, and the unbounded one must not be called.

**This is a bridge between synchronous and asynchronous code, and nothing more.**
Reaching for it often is the signal to step back: make the surrounding code async, write an `ASYNC_TEST`, hand the async to a caller that can await it.
In a library's tests it is a `blocking-wait` lint finding, allowed by file only where the wait, or a scheduler the test owns, is the subject.
Calling it from inside a frame is legal and participates rather than idling, but every blocked thread is one that cannot help — overused, that is how a graph starves or deadlocks.

`cc::async_blocking_get_on(scheduler, root)` names a scheduler instead of taking the ambient one, for code that owns one and means *that* one: a benchmark measuring a pool, a test standing one up.
Its `try_` form keeps the optional, because a named scheduler genuinely can run dry with the graph unfinished — see [Multi-scheduler correctness](#multi-scheduler-correctness).

`run_one` / `run_until` / `drain` are the underlying pump, and the pump is what you need when a graph parks on a manual node.
Nothing progresses while you are not inside it, so call it again after the external push.

```cpp
cc::singlethreaded_scheduler sched;
cc::async_worker_scope scope(sched);
root->schedule();
sched.run_until([&] { return root->is_ready(); }); // interleave an external push here, then pump again
```

### Publish all-but-one

A node's poll loop drives one dependency inline on its own stack, so enqueuing *that* one would be pure churn.
It would be popped later as a ready no-op, and until then the queue's strong handle would pin it alive.
The loop therefore publishes only the **other** dependencies, and only when `async_scheduler::has_steal_capable_peers` says someone could actually claim them.
`require()` neither schedules nor subscribes: the poll loop owns both, and schedules whatever is left before it parks.

For a `singlethreaded_scheduler` chains and single-dependency transforms enqueue **nothing at all**.
For a pool, a fan-out of n publishes n−1 stealable siblings, at every worker count — a 1-worker pool is still steal-capable, because the participating `blocking_get` caller is a second claimant.

This is a lifetime property as much as a performance one: a queued entry is a strong node handle, so work abandoned in a queue pins its graph alive.
The `async - a reused singlethreaded_scheduler settles empty after each graph` test pins that.

A published sibling costs **two refcount atomics**: `route_after_schedule`'s `from_alive`, and the worker dropping the handle after `poll()`.
The deque round-trip itself has none — an entry is a raw pointer whose strong count is moved in and out by `cc::shared_ptr`'s `release` / `adopt`, a load and a store rather than an RMW.
Those two are inherent to a queued entry co-owning its node, so removing them means changing node lifetime, not the scheduler.

### Multi-scheduler correctness

A node or subgraph **may be reached from more than one scheduler at once**.
An outer API alternating single- and multi-threaded computation over shared asyncs visits one subtree from a `singlethreaded_scheduler` and an `async_thread_pool` concurrently.
This is supported and must stay correct.
It is **not optimized for** — performance for a genuinely shared subgraph is not a goal, only correctness.

**Guaranteed under concurrent scheduling:** no data race and no double-compute, whichever scheduler runs a node.
At most one thread polls it (`try_begin_running`), and a per-node spinlock serializes state transitions and continuation bookkeeping.
A dependency completing while the node runs records a re-poll rather than enqueuing a second copy.
Continuations are held as `weak_ptr`s, so a wake can never touch a dependent being torn down.

**Not guaranteed: which scheduler runs a node.**
`has_steal_capable_peers` is read from the *current thread's* scheduler.
A `singlethreaded_scheduler` driving a subtree inline therefore forces it single-threaded even where a pool could have parallelized it.
A node can also **migrate mid-flight**: `route_after_schedule` sends a woken dependent to whatever scheduler is bound on the **waking** thread.
A graph driven from an st scheduler can therefore finish on a pool, or the reverse.

That migration is why `singlethreaded_scheduler::try_blocking_get` returns an **optional**.
A drained queue does not mean the graph is stuck, only that *this* scheduler cannot advance its root.
It may be parked on an unpushed manual node, or have migrated onto another scheduler that is still driving it.
`nullopt` is "not from here, not yet": push and retry, or let the owning scheduler finish.
An st scheduler cannot assume it will ever see every node of "its" graph, so it reports rather than asserts.

**`try_blocking_get` / `blocking_get` drain their queue before returning**, with the worker scope still bound.
Migration runs the other way too: a node parked on a pool can be woken on an st thread and enqueued onto the st scheduler, which then stops pumping once *its* own root is ready.
Without the drain that node sits `scheduled` in a queue nobody drives.
`schedule()` / `schedule_on()` are idempotent on `scheduled`, so no other scheduler can reclaim it and a `pool.blocking_get` on it would hang.
The drain settles any migrated-in node instead: completed, or re-parked as `blocked` and re-woken later onto whichever scheduler finishes its dependency.
It runs that work single-threaded on the returning thread, the same single-threading a shared subtree already incurs here.
The drain is a no-op in the common case: publish-all-but-one leaves the queue empty once the root is ready.

Externally produced values use a promise-style node:

```cpp
auto ext = cc::make_async_manual<int>();   // external_pending until pushed
// ... a dependent that requires ext parks ...
ext->push_value(41);                       // wakes parked dependents
```

## Zero-copy access & consuming

```cpp
int const* v = a->try_value();               // non-owning; null unless ready with a value
int const& x = a->value();                   // same, but requires has_value()
cc::async_error const* e = a->try_error();   // non-owning, typed E const*; null unless ready with an error
bool r = a->is_ready(); bool ok = a->has_value(); bool bad = a->has_error();
```

`try_value()` / `value()` / `try_error()` reach **into** the node's payload — copy-free, and stable for as long as your handle keeps the node alive.
They are the whole of `async<T const, E>`, so they work on a view too.

### Owner-side access

An async is not a shared-immutable.
After completion one party is often the only one left, and moving a big payload out or editing it in place beats copying it — so `async<T, E>` carries a writing half that its view does not:

```cpp
int* p = a->try_mutable_value();   // null unless ready with a value
a->mutable_value() = 7;            // requires has_value()
auto v = a->take_value();          // requires has_value(); MOVES the value out
auto e = a->take_error();          // requires has_error(); MOVES the error out
```

What must hold is **no concurrent access**, which is weaker than sole ownership: two owners sequenced by their own happens-before are fine, which is why none of this checks the reference count.
What is *not* enough is readiness — a node is published once, and a dependent that already read the value has no reason to re-acquire.
A mutation racing a reader is a data race however ready the node is.

Both `take_*` leave the node in `ready_value` / `ready_error` over a moved-from husk, which teardown still destroys.
So **any other live handle's later `try_value()` / `try_error()` reads that husk.**
`take_error()` is the sharper of the two, because its loss is silent: the node still reports `has_error()`.
Every later `propagate_error()` on it hands back an error re-materialized from a message that is now empty.
Take an error only from a node nothing else will ever read.

Hand out `shared_async<T const, E>` and none of this is reachable — that is what the view is for.

### Consuming the whole handle

```cpp
cc::result<int, cc::async_error> r = cc::into_result(cc::move(a));  // a must be ready; MOVES value/error out
```

`into_result` takes the handle by value and moves the payload out into a `cc::result<T, E>` — `take_value` / `take_error` in one step, over a handle it consumes.
`T` must be move-constructible; an immovable `T` is a compile error by design, so read it in place via `try_value()`.
A read-only `shared_async<T const, E>` cannot be consumed at all.

### Born-ready factories

For a value/error known up front, skip the frame and scheduling entirely:

```cpp
auto rv = cc::make_async_from_value(42);                          // ready_value, drivable as a dependency
auto re = cc::make_async_from_error<int>(async_error::make_cancelled());
auto ri = cc::make_async_from_value_emplace<Immovable>(7);        // build T in place (immovable T ok)
// also make_async_from_error_emplace<T, E>(args...)
```

## `co_await` / `co_return`

A coroutine **is** a compute frame.
The frame contract — re-entrant, polled repeatedly, never moved, resolving through the context — is one-for-one what a coroutine gives you, so the layer in
[`async_coroutine.hh`](../../src/clean-core/thread/async_coroutine.hh) adds **no node state at all**.

| frame contract | coroutine |
|---|---|
| polled again once dependencies are ready | `h.resume()` |
| state persists, frame never moved | the coroutine frame is stable heap storage |
| `require(dep)` then `wait_for_dependencies()` | `await_suspend` requires, then suspends |
| `resolve_to_value` | `co_return` |
| exception containment | `unhandled_exception()` |

Including that header is what makes a function returning `shared_async<T, E>` a coroutine — `async.hh` alone does not, and `<coroutine>` never reaches it.
A graph that does not await pays nothing: no field on the node, no branch in `poll()`.

```cpp
cc::shared_async<int> load(cc::string path)      // COLD: calling load() runs nothing
{
    auto const& bytes = co_await read(path);     // a failed read short-circuits
    co_return parse(bytes);
}
```

### Lazy by default, like every other spelling here

The two coroutine return types map one-for-one onto the two factories, and the plain one is the lazy one:

| return type | means | mirrors |
|---|---|---|
| `cc::shared_async<T, E>` | **cold** until something requires or schedules it | `make_async_lazy` |
| `cc::async_scheduled<T, E>` | scheduled at its initial suspend; converts to `shared_async<T, E>` | `make_async_scheduled` |

That is the same rule the rest of the system follows — *"there is deliberately no plain `map` that hides which of the two you get"* — and a coroutine must not be the exception.
An eager default would also make the meaning of a call site depend on **ambient** state, since scheduling is a no-op with nothing bound to route to.
The same line would then start work in production and nothing in a test, with neither reading written down anywhere.

Eager scheduling has to live in the **return type** rather than in something the caller opts into afterwards.
It happens at the initial suspend, which is over before the caller ever sees the handle.
It cannot move into `get_return_object` either: the coroutine is not suspended there yet, so a peer could resume a frame still inside its own ramp.

`cc::async_start(h)` is the explicit "and go" for a handle you already hold.
It is idempotent, and a no-op where nothing could be reached — no worker scope bound and no compute scheduler — which leaves the node cold rather than asserting.

**`co_await` never starts work.**
`require()` is a wakeup edge, and one await parks on one dependency, so **awaiting two cold asyncs in sequence runs them in sequence**.
That is the cost of the lazy default, and `cc::async_all` is the answer: it requires every dependency before parking, so the poll loop can publish the rest for peers to steal.
It hands back nothing — read each value with a plain `co_await`, which no longer suspends once the node is ready.

```cpp
co_await cc::async_all(a, b, c);            // one park, on all three
auto const sum = co_await a + co_await b;   // neither suspends

auto const x = cc::async_start(load(p));    // the other way: start them, then await
auto const y = cc::async_start(load(q));
auto const both = co_await x + co_await y;
```

### Failure short-circuits without unwinding

A failed dependency means the coroutine is **never resumed**.
The frame destroys it while suspended — which runs the destructors of every in-scope local — and resolves the node with the propagated error.
The rest of the body is skipped, and so is any `catch` in it.
That matches the `make_async_*` sugar's short-circuit, and it avoids both an unwind and the message re-materialization a throwing `await_resume` would cost the default `async_error`.

Three writers share **one** failure slot on the promise — a dependency short-circuit, an escaped exception, and `cc::async_fail` — and the frame is the only reader.
`co_await cc::async_settled(a)` waits without short-circuiting, and leaves you to read `a->try_value()` / `a->try_error()`.
`cc::async_as_result(a)` is the same wait handed back as a `cc::result`, at the cost of a copy.

A plain `co_await a` hands back a reference into the node, which a move-only value cannot leave through.
`co_await cc::async_take(cc::move(a))` moves the value out instead, and still short-circuits on failure; any other handle to the node afterwards reads a moved-from value.

`co_await cc::async_fail(e)` is the uniform failure spelling.
`co_return cc::error(...)` also works, but only for a non-`unit` `T`.
`return_void` and `return_value` cannot coexist, so a `cc::unit` coroutine keeps the bare `co_return;` and fails through `async_fail`.

### What it costs

One heap allocation for the coroutine frame, on top of the node.
It cannot be elided, since the handle escapes into the node, and it goes through the same slab the node does (`promise_type::operator new`).

The node's stored frame is that one handle behind a reserved home word: **16 B, always inline**, so a coroutine never spills into the boxed `cc::unique_function`.
The word is reserved in every coroutine so that a hop can home the node later without touching the frame.
The useful comparison is therefore *a lambda frame that spills* — above the 24 B budget a closure boxes anyway, so at that size a coroutine costs the same.
Below it, the small lambda frame remains the zero-allocation path, deliberately.

### `async_yield`

`co_await cc::async_yield()` maps onto `async_step_status::yield`: the node goes running → scheduled and is re-enqueued.
It is deliberately a narrow tool, and it is **not** cooperative multitasking.
A worker pops its own deque bottom LIFO, so an otherwise idle one pops the yielding node straight back — a re-poll plus a queue round trip.
What it does buy: the node becomes **stealable** by a peer while it sits there, and work pushed after it runs first.
It is not how you wait for something external — that is a manual node, pushed by whatever completes it, rather than a yield loop burning a worker.

### The sharp edges

* **Coroutine parameters are captured by their declared type**, so a reference parameter dangles across the first suspend.
  Take them **by value**.
* **`T` must be movable** — `co_return` moves the result through the promise.
  An immovable `T` stays on the raw-frame emplace API.
* **An unhomed coroutine can resume on a different thread than it suspended on.**
  Nothing may be held across its `co_await` that is bound to a thread — or give it a home, see [Homes](#homes), and every segment runs there.
* **Dropping a started coroutine's handle does not cancel it**: the schedule queue holds the node, and the system is cooperative throughout.
  Dropping a *cold* one, by contrast, simply destroys it — nothing ever ran.
* `co_await a` yields a `U const&` **into the node's payload**, so reading it copies nothing — but binding `auto const&` to the result of awaiting a *temporary* dangles once the full-expression ends.

## Concurrent execution: `async_thread_pool`

`cc::async_thread_pool` ([`clean-core/thread/async_thread_pool.hh`](../../src/clean-core/thread/async_thread_pool.hh))
is a **work-stealing** scheduler that runs graphs on real threads.
Each worker owns a lock-free **Chase-Lev deque** ([`impl/chase_lev_deque.hh`](../../src/clean-core/thread/impl/chase_lev_deque.hh)) and pushes/pops its own bottom end LIFO.
Freshly spawned children therefore stay hot, and the common path takes no cross-thread sync at all.
Idle workers steal from the top of a *randomly chosen* sibling's deque, which is the only place threads meet.
A shared, mutex-guarded injection queue takes work from foreign threads, oldest first.
It is deliberately not lock-free: only genuinely foreign submits reach it — a worker waking a node enqueues locally — so it is cold by construction.
**A busy worker still reaches it**: every `injection_every` picks it takes injected work ahead of its own deque, while the queue holds any.
Without that a pool its own work keeps busy never runs what another thread woke, an I/O completion or an actor's reply, for as long as it stays busy.

```cpp
cc::async_thread_pool pool(cc::recommended_worker_count());
cc::scoped_compute_async_scheduler const ambient(pool);  // every async now belongs to this pool
auto root = build_graph();
int v = cc::async_blocking_get(root);                    // participate in the pool, block THIS thread
```

`participate_until_ready` is what a drive on a pool does: the calling thread borrows a pool slot and runs the graph itself, stealing like any worker.
It parks only once there is nothing left for it to run.

**Parked, it is still a sleeper of the pool**, registered the same way an idle worker is, so injected work wakes it as well as its own root completing.
That is not an optimization but the thing that keeps a nested drive from deadlocking the pool.
A graph parked on an EXTERNAL push finishes in two steps: a foreign thread resolves the promise, then a pool thread runs the continuation.
A participant asleep on the root alone would never hear the second.
With every thread of the pool parked that way the continuation strands in the injection queue, each thread waiting for work only another of them could run.
It still returns only once the root is done, so `async_blocking_get_on` keeps its meaning.

It is legal from inside a worker, where it becomes a nested drive — the price being that unrelated work then runs on that thread in the middle of a frame.
A nested drive REUSES the slot the thread already holds rather than claiming a second one: there are only `external_slot_count` of them, and one per nesting level runs them out.
Only a genuinely foreign thread finding every slot taken falls back to submitting the root and blocking on the completion hook alone, which is the one park that stays deaf to the pool.

The node machinery is thread-safe under this — see [Multi-scheduler correctness](#multi-scheduler-correctness) for exactly what is and is not guaranteed.

### Without threads

On a platform with no OS threads — WebAssembly, or any build configured `-DSC_THREADS=OFF` — the pool does **not** disappear.
Gating the type on `CC_HAS_THREADS` would push the branch into every caller, so it keeps its whole API and falls back instead.
No threads are started, `worker_count()` is 0, the constructor's count is ignored, and `enqueue` / `submit` push onto a LIFO queue that `blocking_get` pumps on the calling thread.

One decision produces all of that: constructing `async_scheduler(false)` — **no steal-capable peers**.
The poll loop publishes a node's dependencies only for peers to steal, so with none it drives the whole graph inline on the caller's stack and the queue stays empty on the common path.
Nothing to steal means no deques, nobody to wake means no wake protocol, nobody to park behind means no condvar.
What is left is `singlethreaded_scheduler`'s behavior reached through the pool's API, with the node's spinlock compiled away — the only thread that could hold it is the one asking for it.

The one thing it cannot do is **wait**.
A graph parked on work only another thread could deliver never completes, and `blocking_get`'s `is_ready()` assert reports that rather than hanging.
That is the same boundary `singlethreaded_scheduler::try_blocking_get` draws with its nullopt.

The pool's own tests ([async-pool-test.cc](../../tests/thread/async-pool-test.cc)) run in **both** modes; only the ones that genuinely need a second thread are gated.

### The hot path costs no shared RMW

The design rule is **no MPMC contention when nobody is actively stealing**, and what matters there is **coherence traffic, not instruction count**.
A `fence(seq_cst)` drains *this core's* store buffer: it touches no memory and invalidates nothing, so N cores fencing cost O(1) each.
A `lock xadd` on a shared counter needs the line **Exclusive**, so it invalidates every other core's copy and ping-pongs — O(N).

Publishing a node therefore compiles to ~15 instructions with **zero refcount atomics** and exactly one locked instruction — the fence, which clang lowers to a `lock inc` on a **private stack slot**.
The `_sleepers` check that follows is a relaxed load of a shared, read-mostly line, and the whole wake path is branched over when nobody is asleep.

The deque holds **raw node pointers**, not handles: a Chase-Lev slot is read speculatively by thieves that may lose the race for it, so it cannot hold a smart pointer at all.
Each entry owns one strong count by hand, via `cc::shared_ptr`'s `release` / `adopt` pair.
**The pool therefore owes every queued entry a release** — `~async_thread_pool` drains its deques after joining.
Without that, abandoning a 131k-node graph leaks ~49k nodes, which the `async - destroying a pool releases work abandoned in its deques` test pins.

**Wake protocol.** There is deliberately no counter of claimable work.
A worker's scan of the deques already answers "is there work", so a counter would be a hot-path RMW serving a cold-path question.
It is a Dekker store-load cross-pairing instead, and both sides pay:

* the producer's push ends in a **relaxed** `_bottom` store, so it fences before loading `_sleepers`;
* a would-be sleeper does a seq_cst RMW on `_sleepers`, then **re-scans** before committing to the condvar.

Seq_cst gives one total order over the two, so at least one side sees the other: either the sleeper finds the work, or the producer sees the sleeper and notifies.
The producer still passes through the wait mutex on the wake path — only `wait()`'s atomic release-and-enqueue closes the check-then-wait window, so an epoch counter cannot remove it.
`_wake_epoch` is the condvar predicate: monotonic, and touched only when a sleeper exists.

Workers **spin ~64 rounds before sleeping** — a condvar round-trip is ~1–10 µs against fork-join tasks that cost ~100 ns, so this is worth ~25% on a spawn tree rather than being a micro-optimization.
Steal victims are **randomized** with bounded attempts: a linear scan points every idle worker at worker 0, which is both a contention hotspot and unfair.

**Idle linger** extends that spin by time: `set_idle_linger_us`, 0 by default, keeps an idle thread scanning that long before it sleeps.
It is for a caller whose parallel phases sit between serial ones longer than the spin but shorter than the linger, where a wake would otherwise cost tens of microseconds.
`scoped_async_homes`' `compute_linger_us` sets it for the compute pool.

**The broadcast slot** is one job every idle thread of the pool joins once, which is how a [parallel loop](#parallel-loops) starts on all of them without a node each.
Opening it wakes as many sleepers as the job can use, all of them for a loop as wide as the pool.
A joiner runs it with the pool bound and the opener's ambient context installed, as a dequeued node would.
It is a seqlock with a join count: closing bumps the sequence and waits for the joiners still inside to leave.

### Measured

Scaling is pool-at-P vs pool-at-1-worker, so it is independent of leaf cost.
Judge it against the machine's **performance** cores rather than its thread count — the curve bends at the E-core and SMT boundaries by design.
On an i9-12900H (6P+8E) the five fork-join shapes land between **4.51x and 6.08x**, the reduction at the top and the parallel-for transform at the bottom.
The spawn tree is the pure-overhead metric — its leaves do nothing, so its ns/node *is* the pool's per-node cost, and it falls to **12.2 ns/node** across the worker sweep.
[benchmarks/async-benchmark](../benchmarks/async-benchmark.md) owns the full table, the method behind it, and which columns of a run survive a throttling laptop.

### Routing to a specific pool
Every worker in a pool serves all of that pool's work, and steals are always eligible.
A node with no active worker scope and no explicit target routes to the installed **compute** scheduler.
To start a graph on a *specific* pool, submit its root there — `async_blocking_get_on(pool, root)`, or the lower-level `root->schedule_on(pool)`.
That places where the graph starts, not where it stays: a woken node migrates to whichever thread wakes it.
To keep a node on one scheduler for its whole life, give it a home — see [Homes](#homes).
Build and coexist as many pools as you like; only one may be the installed compute scheduler at a time.

### Node layout (size & locking)

A node is a **16 B header** followed by a payload slot; `async<int>` is **64 B — one cache line**, cacheline-aligned so unrelated nodes never share a line.

The `async<T const, E>` layer in between adds nothing: single, non-virtual, member-less inheritance, so the base subobject stays at offset 0 and `sizeof(async<T const, E>) == sizeof(async<T, E>)`.
That equality is required, not incidental: the ops descriptor's size class is computed off the typed node, while `make_shared` allocates the derived one.
So it is pinned by a `static_assert` in `async<T, E>` and by the 64 B guards in the tests.

* **16 B header** — one `atomic<u64>` intrusive refcount plus one `atomic<u64>` control word.
  The refcount is fused, strong in the high half and weak in the low half, so a handle is one pointer with no separate control block.
  Fusing is what lets the last strong drop test both halves with a **single acquire load** and skip both locked RMWs when it is the sole owner (`cc::fused_refcount`, see [Cost](#cost)).
  The control word is a **tagged pointer**: a 64-aligned `async_type_ops const*` in the high bits, and the homed flag + lifecycle state + wake-pending flag + spinlock bit in the low 6 bits.
  The homed bit is almost all of what homes cost an unhomed node, since most sites that read it already hold the word in a register.
  [The benchmark](../benchmarks/async-benchmark.md#homes) measures the rest.
  There is **no C++ vtable** — `async_type_ops` is a static-constexpr descriptor carrying the typed value/error destructors, the inline frame's invoke/destroy, and the node's size class.
  It is keyed on `(size class, value-teardown, error-teardown, frame-invoke, frame-destroy)` rather than on `(T, E)`, so it **collapses**.
  A trivially-destructible type uses a null teardown.
  Every *frameless* async — manual/push, born-ready — whose payloads land in the same size class with the same teardowns shares one instance.
  `async<int, async_error>` and `async<float, async_error>` therefore get the same pointer.
  A framed descriptor is one instance per closure, which costs nothing: each closure already emits its own code.
  `is_ready()` / `is_cold()` are lock-free acquire loads of the word.
  Both words are `cc::atomic`, so a no-threads build gets plain loads and stores here and the spinlock bit compiles away entirely — nothing can contend it (see [Without threads](#without-threads)).
* **Payload slot (offset 16), one hand-managed union.**
  The unresolved arm and the compute frame are **mutually exclusive with** the resolved value ⊍ error.
  The arm matters only before completion and the value/error only after, so they share the slot, discriminated by the node state.
  The 24 B arm is **ambient 8 + deps 8 + conts 8**, and the compute frame is the payload **tail** immediately after it.
  Those three sit at fixed payload offsets 0/8/16, so the untyped base reaches all of them — and the frame — by constant offset.
  The value is built **straight into the slot** at resolution, over the arm, and over the frame's bytes too once it is larger than 24 B.
  Completion destroys the frame, steals the continuation head under the node lock, tears down the rest of the arm, constructs the value/error, and publishes `ready` **last**.
  A late subscriber therefore never observes `ready` before the result is in place.
  A large `T` **grows the node naturally**, with no inline cap: `async<int>` / `async<vector<T>>` / `async<string>` are one line, a bigger `T` spills onto further lines.
* Both heads are **one tagged word**: `0` is empty, bit 0 clear is a single inline entry in the high bits, bit 0 set is a slab-backed spill list (nodes are 64-aligned, so the low bits are free).
  The common single-dependency / single-dependent case therefore pays no allocation.
  The continuation head's entries are weak, and its inline slot holds its one weak count by hand (`weak_ptr::adopt` / `release`).
  A second dependent, and every one-shot completion latch, promotes that entry into the list.
* **The compute frame is stored inline** in the payload tail, which on a one-line node leaves it **24 B** — the wrapper's captured `f` plus its `shared_async` dependency handles.
  The rule of thumb is `sizeof(captures) + 8·(dependency count) <= 24`.
  It is constructed once, invoked, and destroyed **in place**, never moved, so parking is free and an immovable frame works (`make_async_lazy_emplace`).
  Running and destroying it are two more `async_type_ops` entries, keyed per frame type.
  A closure that does not fit falls back to a boxed one-pointer `cc::unique_function`, which itself always fits.
  Two things about that budget are easy to trip over.
  It is **type-dependent** — a bigger `T` or `E` widens the payload and the frame slot with it, so the *same* closure can box under `async<int>` and stay inline under `async<big_thing>`.
  And its alignment ceiling is **8, not 16**: the payload is 16-aligned at node offset 16, so a frame at payload + 24 sits at absolute offset 40, and an over-aligned closure is boxed.
  Ask `async<T, E>::frame_fits_inline<F>` rather than restating the numbers — a hand-copied budget goes stale silently, and a silent spill is an allocation per task.
* **A homed node's frame slot opens with its home word** — the home's scheduler pointer, with the node's home options in its low bits — and the frame sits 8 B behind it.
  So a homed closure's inline budget is 16 B rather than 24 (`homed_frame_fits_inline<F>`), and every coroutine reserves the word.
  The word is valid only while the node is unresolved: a value larger than 24 B is built over it, which is why every read of it pairs the homed bit with a not-ready state.

The **semantics and the public API are the contract**.
The node layout is not, and can change under the hood as the system matures without breaking callers.

## Parallel loops

**`cc::async_parallel_for(n, body)` runs `body` over every index of `[0, n)` on the threads of the scheduler it runs on, and is one async.**
Header [`async_parallel_for.hh`](../../src/clean-core/thread/async_parallel_for.hh).

```cpp
co_await cc::async_parallel_for(n, [&](isize i) { out[i] = f(in[i]); });             // per index
co_await cc::async_parallel_for(n, [&](isize begin, isize end) { ... });             // per chunk
co_await cc::async_parallel_for(n, body, {.grain = 1024});                           // bodies of a few ns
```

* **Cold, like every async**, so awaiting it is what runs it; `cc::async_blocking_get` is the bridge from synchronous code.
* **The body is owned.** It is moved into the loop, so a loop held across a suspension cannot dangle; capture by reference what it works on.
  It is destroyed on the thread that resumes the awaiter, before that resumes.
* **Inline where a fan-out cannot pay**: on a scheduler without steal-capable peers (`singlethreaded_scheduler`, a thread home, a pool without threads), and for a range of one grain or less.
  On a single-threaded scheduler the indices run in order.
* **A throwing body fails the loop**, as `cc::async_all` fails on a failed member.
  Nothing unclaimed runs after that; chunks already running finish first, so no body runs once the loop has settled.
* **The grain** is how many indices a thread claims at a time; 0, the default, picks n / (64 · parallelism), at least 1.
  A claim is a CAS on a line only the claiming thread writes, so a small grain stays cheap: only bodies of a few nanoseconds want a larger one, not bodies of a few hundred.
* **Nesting works.** A body that blocks on an inner loop participates in it; an inner loop that finds the broadcast slot held starts its helpers as nodes.

How it works, because the costs follow from it:

* **One helper per thread, each owning an even slice of the range.** A helper pops a grain off its own slice's front.
  Once that is empty, it steals the back half of another slice, or the whole of one at most a grain long.
  Slices rather than one shared counter: at grain 1 over 5 ns bodies the counter ran 8× slower than serial, the slices 3.5× faster.
* **Helpers start through the pool's broadcast slot**, `async_scheduler::try_open_broadcast`: one job every idle thread joins, with no node per thread.
  Where there is no slot, or another loop holds it, they start as a tree, each helper scheduling two more as it begins.
  The caller scheduling every helper itself put ~0.45 µs between consecutive helpers, so the last of 31 began 24 µs late.
* **No helper outlives its loop.** Through the slot, a countdown of indices pushes a manual node the loop awaits, and closing the slot waits for the joiners still leaving.
  As a tree, each helper awaits the two it started, and the loop's frame is the root.
* The scheduler's `parallelism()` sizes the fan-out: a pool's workers plus the driving thread.

**A sleeping pool is the cost this does not remove.**
Waking 31 workers after a millisecond of serial work took ~50 µs on Windows, against a loop of ~20 µs; one `notify_all` still releases the sleepers one after another.
For parallel phases between short serial ones, `async_thread_pool::set_idle_linger_us` keeps idle threads scanning that long before they sleep, at the price of the cores it burns.
[benchmarks/async-benchmark](../benchmarks/async-benchmark.md#parallel-loops) has the numbers.

## Homes

**A node with a home runs every segment of its frame on that home**: its first poll, every resume after a wake, every yield.
Without one, a woken node runs wherever the scheduler that woke it is, which is right for compute and wrong for a window, a swapchain or an imgui frame.
A home is any `async_scheduler` — a pool, or a `cc::thread_bound_scheduler` that exactly one thread drains.
It is a word in the node rather than a wrapper node that posts to an executor, because a wrapper places only the *first* segment: a wake still resumes the frame on the waker.

```cpp
// a factory node, homed at creation
auto const present = cc::make_async_scheduled_on_main([&](image const& img) { swapchain.present(img); }, rendered);

// a coroutine hops as its first statement, and stays
cc::shared_async<cc::unit> upload_texture(sg::context& ctx, cc::string path)
{
    co_await cc::async_resume_on_main();
    auto const decoded = decode_png(path);  // cold and unhomed: decoded on compute, never here
    auto const& img = co_await decoded;     // resumes on main, whichever pool thread finished the decode
    ctx.upload(img);
    co_return;
}
```

### What a home guarantees

- **Every segment of the node's own frame runs at home.**
  A wake routes the node home, never to the waking thread.
- **A homed node is never driven inline off home.**
  A driver that reaches one on another thread is refused, and treats it like a dependency running elsewhere: schedule, subscribe, park.
- **A home beats an explicit target.**
  `schedule_on(pool)` and `async_blocking_get_on(pool, root)` on a homed node mean "wait for its home".
- **A home is never inherited.**
  A node a homed body creates or starts is unhomed unless it is created with a home, and a thread home forwards such work to compute.
- **Reading a result is unconstrained**, from any thread, once the node is ready.

### Spelling one

- **Factories**: `make_async_lazy_on(home, [options,] f, deps...)`, `make_async_scheduled_on(...)`, `make_async_lazy_on_emplace`, and `make_async_lazy_on_main` / `make_async_scheduled_on_main`.
- **Hops**, coroutines only: `co_await cc::async_resume_on(h[, options])` makes `h` the node's home and resumes there, and every later segment runs on `h` until another hop.
  It does not suspend when the coroutine is already running where `h` is bound.
  `async_resume_on_main()`, `_compute()` and `_io()` name the well-known homes.
- `co_await cc::async_set_home_options(options)` changes options in place and never suspends.
- `co_await cc::async_run_on(h, f)` runs `f` as a child homed to `h` and hands back its value, without moving the body.
- `node->try_home_cold(h[, options])` homes a node that has not started, from outside its frame — for a host placing a graph it did not build, as a test runner does.
  It returns false and changes nothing unless the node is cold and its frame reserved a home word, which only coroutines and the `_on` factories do.

A hop resets options to the target's defaults unless it is given its own, because options describe a node's relation to its *current* home.
Threads off, a hop still re-queues, so the rest of the body runs at that home's next pump point exactly as it would with threads.

### Options

The home word carries a node's options beside the home, so they cost nothing that is not homed.
`async_scheduler` is 64-aligned — free, since a process holds a handful — which leaves six bits; four are used, and the rest are room for later options.

- **`inline_deps`** — whether a homed node drives a not-yet-started dependency on its own stack.
  `any` is the throughput choice; `same_home_only` sends every unhomed cold dependency to compute and parks, so a main-thread body never decodes on main by accident.
  `home_default` defers to the home: `same_home_only` for a thread home and for the io pool, `any` for a pool.
  **`same_home_only` tries only the first pending dependency inline before parking.**
  When that one is unhomed and a later one is homed to the same home, the node parks and the later dependency is run at the home's next pump instead of on this stack.
  That is correct, only slower than it could be; scanning past the first for a same-home cold dependency is the fix, and it is not built.
- **`teardown`** — `anywhere` (the default), or `at_home`: a node homed to a thread home and dropped before it ever resolved releases its frame's captures on that thread.
  A pool or singlethreaded home has no one thread to route to, so there `at_home` tears down wherever the last handle drops.
  **It covers a never-resolved frame only.**
  A resolved node already destroyed its frame at home, inside its own poll, and its value is built over the home word, so there is no home left to route a value's teardown to.
  A type whose destructor is thread-bound has to handle that itself.
  A deferred teardown needs a live pump: a node abandoned after its home stopped pumping keeps its captures rather than releasing them on the wrong thread.
  So a loop that stops ends with `home.drain()` — `cc::main_thread_scheduler().drain()` for the main loop, which nexus does at the end of every run.

- **`sticky`** — the node is bound, as it is homed, to one thread of its home, which runs every segment of it.
  A pool binds each sticky node to one of its workers in turn, through a home it keeps for that worker: nobody names a worker.
  Only that worker takes from it, never a thief and never a foreign thread participating, which would strand the node once it left.
  A home that runs everything on one thread is sticky already, and binding it keeps it.
  **It is for a frame whose thread-bound state outlives a segment**, as a fiber's does.
  A compiler computes a thread-local's address once in a function and keeps it across calls, clean-core's own per-thread allocator included.
  clang-cl ignores MSVC's `/GT`, which would stop that.
  The price is balance: a woken node waits for its own worker even while others are idle, so many sticky nodes per worker balance better than a few.

### Well-known homes

cc names the places work runs, and the application sizes them.

- `cc::main_thread_scheduler()` — a thread home bound by `cc::mark_current_thread_as_main()`, and never destroyed.
- `cc::compute_scheduler()` — the installed compute pool.
- `cc::io_scheduler()` — the installed io pool, or compute when there is none.
  It is a pool of its own rather than a task class inside compute, because a body blocked on io would otherwise hold a compute worker.

A library names these rather than creating a pool of its own, which is what keeps several libraries from oversubscribing one machine.
It still creates a `thread_bound_scheduler` for a thread it genuinely owns.

### Blocking on a home thread

**Every blocking wait on a home's owner thread runs that home between its steps.**
A main thread blocked in `cc::async_blocking_get` on a graph with a main-homed step in the middle would otherwise wait forever, and the wait and the step usually live in different libraries.
Pool participation, the no-slot fallback, `async_drive_until_ready` and `cc::thread_pump_all()` all do it; a push to a home whose owner is parked wakes it wherever it parks.
`thread_pump_all` reaches the home through one TLS read rather than a registry entry, so a threaded sweep with nothing registered stays one atomic load.

### Who drives a pump

**An unthreaded component is driven by the loop that owns it, and a thread parked in a pool never sweeps.**
The loops that sweep the registry are a frame loop or a test calling `cc::thread_pump_all()`, and `cc::pump_main_thread()` with nexus's main loop.
So is a blocking drive on a scheduler with no threads of its own.
**Nothing sweeps on a clock.**
A pump that gains work says so with `cc::thread_pump_notify()` — a post to an unthreaded actor does it for you, and so does registration — and a loop parked on that signal wakes and sweeps once.
`cc::impl::async_parker` is that park: it ends on the awaited node resolving, a pump signalling when the park drives pumps, or the thread's home getting work.

**Why parked pool threads stay out of it — this has been tried.**
Letting them sweep makes awaiting an unthreaded component from any pool thread work, first by sweeping in short timed slices and then by waking every parked thread on each notify.
Both hand a component's handlers to whichever unrelated thread happened to be parked.
A test pumping its own io_system then races that thread over the state its handlers write.
And a hand-driven cycle finds the component busy elsewhere, so it returns before the work it asked for has run.
The slices were a timer besides, and the prompt wakes made the race common rather than rare.
In a threaded build every unthreaded component is test-only or loop-owned by intent, so the rule costs nothing real.

**So a coroutine awaiting an unthreaded component runs where its loop is**: homed to the main thread (`main_thread` on an `ASYNC_TEST`), or in a program whose frame loop pumps.
Awaited from a plain pool thread, it waits until some loop happens to sweep — possibly forever, since no pool thread will.
Without threads none of this applies: the one thread is every loop, and a pool's drive sweeps the registry before it gives up.

**The registry has no owners, so a loop that sweeps runs every registered component, not only its own.**
nexus's run loop on the main thread is such a loop, and it wakes on every `cc::thread_pump_notify`.
So a test that pumps an unthreaded component itself, from a pool thread, races that loop exactly as it would race a sweeping pool thread.
The loop can take the component's reply, and the woken graph then resumes on the scheduler bound on the loop's thread rather than on the test's.
A test that uses an unthreaded component therefore awaits it from `main_thread` instead of pumping it; blob-cache's tests are the worked case.

**A home is never re-entered from inside one of its own bodies.**
A blocking wait inside a main-homed body does not run other main-homed bodies, which would see half-finished main-thread state.
A `co_await` is unaffected — it returns to the pump — and so is driving a same-home dependency inline, which is the body asking for exactly that node.
The price is that such a wait on a same-home node deadlocks, inside one function rather than across libraries; turn the wait into a `co_await`.
This is provisional, and worth revisiting with a real use case for nesting.

### The loop's pump

`cc::pump_main_thread(max_ms)` is the event loop's call on the main thread: the main home, one sweep of the pump registry, and — where compute and io have no threads of their own — a step of each.
It repeats until nothing progresses or the budget is spent, checking between the home's items, so one long body overruns the budget.
It returns false only when nothing progressed and the main home is empty, which is when a loop may wait.
A cycle runs only what was queued when it started, so a body that yields in a loop cannot pin the loop.
A user home has the same `pump_for(max_ms)`.

**A scheduler must outlive every node homed to it.**
Each one counts its live, unresolved homed nodes, and `~async_scheduler` asserts the count is zero once a derived destructor has drained its own queues.
A resolved node no longer needs its home, so only work still in flight — or held cold — keeps one alive.

### Strands, not built

A home that any thread may drain, one item at a time, is a strand.
It would give exclusion for synchronous sections that cannot deadlock.
Exclusion never outlives a segment, and a node has one home at a time, so nothing ever holds one exclusion while waiting for another.
It is not built, because the async mutex ([Exclusion](#exclusion)) covers the cases that exist and a strand cannot hold across a suspend.

## Exclusion

**`cc::async_mutex<T>`, `cc::async_shared_mutex<T>` and `cc::async_semaphore` park a waiting async instead of blocking its thread.**
A pool worker blocked on a `cc::mutex` is a core doing nothing while work queues behind it; a contended async lock suspends the node, and the worker runs something else until the lock is handed over.
The "tag" a caller wants to be exclusive on is simply the mutex object.

```cpp
cc::async_mutex<asset_table> assets;                     // owns what it protects, like cc::mutex
auto const table = co_await assets.lock();               // parks on contention
table->insert(key, value);                               // may co_await while holding it

cc::async_shared_mutex<config> settings;
auto const read = co_await settings.lock_shared();       // readers share
auto const write = co_await settings.lock();             // a writer is alone

cc::async_semaphore uploads(4);
auto const permit = co_await uploads.acquire();          // at most four at once
```

- **Spellings.** `co_await m.lock()` in a coroutine, and `m.try_lock()` for an optional guard that never waits.
  A raw frame uses `m.lock_async()`: a `shared_async<guard>` to require, then `take_value()` exactly once.
  Dropping a `lock_async()` handle untaken, before or after it was granted, gives the lock back.
- **A guard may be held across a `co_await`** and released on whichever thread the node resumes on.
  That is what `std::mutex` cannot do, and what a test body or a multi-step upload needs.
- **FIFO handoff.** Release passes the lock straight to the oldest live waiter, so nothing barges past a queue, and `try_lock` succeeds only on a free lock with no live waiter.
  Under a single-threaded scheduler the order is arrival order, which keeps tests reproducible.
- **Writer-preferring.** Once a writer waits, readers arriving after it wait behind it, and when it leaves the readers queued up to the next writer are admitted together.
  So a reader asking for a second shared lock while a writer waits deadlocks: shared locking is not recursive, and neither is exclusive.
- **Threads off, this is real exclusion.** A holder suspended across an await contends with every other node that wants the lock, on one thread as on many; only the atomics degrade.
- **Deadlocks are a mutex's deadlocks**, plus one shape of its own: a lock held across a `co_await` of something that needs the same lock.
  Take several locks in a fixed order, as with any mutex.
  A dying homed coroutine that holds or awaits a guard and asks for `at_home` teardown keeps the lock until its home runs that teardown.

**How a waiter waits.**
One counted, FIFO, head-of-line permit core serves all three: a mutex is one permit, a writer takes all of a shared mutex's and a reader one, a semaphore is its count.
The uncontended acquire and release are one CAS each on the core's own word; contention takes a spinlock.
A waiter is a manual grant node the queue holds *weakly*, and release pushes a live guard into the oldest one still alive.
A waiter dropped before its turn fails to lock and is skipped, and one dropped after it releases the guard through the grant's value teardown — so cancelling a wait needs no unlinking at all.
Dead waiters are skipped on every release and on every arrival, so a dropped writer never holds back the readers that come after it.
A live waiter queued behind a dead one still waits for the next release or arrival, since nothing wakes the queue when a waiter is dropped.
Consumed entries are compacted away once they are half the queue, which keeps it bounded under contention that never lets it empty.
That costs one node allocation per contended wait, which is noise beside the sections this is for.

**The option not taken, recorded for when the allocation matters:** intrusive waiter records living in the coroutine's awaiter.
They would be parked by a new `async_step_status::park`, which leaves a node `blocked` with no dependencies.
It removes the allocation, and `park` is the primitive a condition variable or an async event would want too.
It costs a new switch arm in `poll()` and an unlink that races a concurrent grant, which is why it waits for a measurement that asks for it.

## Detached work

**`cc::async_backlog` tracks work a component started and does not await itself, so someone else can wait until all of it has settled.**
A cache that starts a compile on a miss detaches it: the compile runs to a result whether or not the caller that asked still holds it.
So does an actor request whose promise nobody reads.
Nothing else can answer "is everything this component started done?", which is what a test must know before it ends and a teardown before it destroys what the work references.

```cpp
cc::async_backlog backlog;                                // one per component that detaches work
return backlog.start(compile(desc));                      // cc::async_start, for work nobody has to await
backlog.track(promise);                                   // already running, or a manual node an actor will push

co_await cc::async_settled(backlog.settled());            // every started, tracked node has settled
co_await cc::async_settled(cc::async_backlog::settled(all)); // several backlogs, listed upstream first
```

- **Entries are weak.** A backlog never keeps work alive, and a node that is gone or settled counts for nothing.
  Tracking compacts dead entries away once the backlog doubles past what last survived, so one nobody settles stays bounded by its live entries.
- **Gone means torn down.** A node dropped before it resolved fails a weak lock at once, yet its teardown runs after: its frame's captures and its context go only then.
  So such an entry counts until that teardown ends, which marks the node `torn_down`, and `settled()` polls until it has.
  The teardown runs on the thread that dropped the last handle, or on the node's home when its options ask for that; a waiter on that home's thread runs the home meanwhile.
  A node that resolved needs none of this: it let go of both as it resolved, so only the dropped-unresolved branch writes the mark.
- **Cold nodes are not waited for**, since nothing may ever start them, and `settled()` never starts one.
  A node tracked cold counts once something starts it, which is how a component can track what it hands out before knowing who drives it.
- **`settled()` waits in rounds.** Each round pins what is pending, waits for it, and sweeps again, so work a settling node tracks on its way out is still waited for.
  The first round is pinned when `settled()` is called, so a backlog with nothing pending hands back a resolved node, which blocking on needs no scheduler.
  Work started after that call is not waited for unless something already pinned tracks it, so take `settled()` after the work it should cover.
  It resolves once a sweep finds nothing, never fails, and its node shares the backlog's state, so it may outlive the backlog.
  Work that keeps re-arming itself never lets it resolve, so a caller that cannot rule that out bounds its wait.
- **Several backlogs settle together** through the static `settled(span)`, in one sweep over all of them.
  List them upstream first: a compile that queues its cache store into a later backlog before it resolves is then never missed.
- **Track the outermost node** of what was detached.
  A node that depends on a tracked one is woken beside the waiter, and can still be finishing when `settled()` resolves.
- **A tracked node must be driven to a result by whoever owns it.** A `settled()` pinning a manual node its producer abandoned stays parked, so track a request only once its actor accepted it.
- **`async_start` stays the plain primitive.** Most of its uses are structured concurrency — start several, await them together — and a default backlog would be hidden global state.
  Detaching is the explicit spelling, on a backlog the component owns.

A backlog answers "is it done", not "whose is it": work it tracks still carries the context of whatever started it, which is what attributes its logging and profiling.

**`cc::async_abandoned_work()` is the one backlog the runtime fills itself**, with work an awaiter stopped waiting for.
`cc::async_all` returns on its first failed member, and the members still running go there.
So do the scheduled or running deps of a parked node torn down because its last handle dropped.
Both are cold paths: a successful `async_all`, a completion and a poll never touch it.

### Work that outlives its frame

**A parked frame dropped unresolved is destroyed at once, and the work below it runs on.**
Its scheduled and running deps go to `cc::async_abandoned_work()`, and a parked dep is torn down in turn, so "below" reaches as deep as the fan-out goes.
Nothing waits for that work before the frame's locals are destroyed: their memory is gone while the work may still be writing it.

**So work a frame starts must own everything it touches**, never reach into the frame by reference.
The trap is a parallel helper written as a lambda coroutine: `[&]` captures, children capturing `&f` or `&results`, a vector of per-task outputs the children index.
It is correct exactly as long as the frame is awaited to completion.
It turns into a use-after-free the first time an awaiter drops it, as a cancellation, a cache eviction or a prewarm nobody reads does.
What shows is a crash or a double free in the children, far from the drop; ASan finds it at once, and a leftover-work report in a test is often its only other trace.

The safe shapes, by preference:

* **Share the state:** what the children read and write lives in a `cc::shared_ptr` that the frame and every child hold, so the last of them frees it.
* **Return, don't write back:** each child resolves to its own result, and the frame gathers them after `async_all`.
* **Own nothing the frame owns:** a child that reads only values it captured by copy is safe by construction.
* **Hold the frame:** where a helper's children must reach into its frame, as a long coroutine's phases do, each child captures `co_await cc::async_this_node()`.
  That strong handle to the coroutine's own node keeps its frame while they run, and lets it go when the last of them is done, so a drop still ends the work there.
  Whatever reads the frame after the children holds it too, the coroutine that awaits them first: its `async_all` reads a span of handles the frame owns.
  The frame itself must not keep that handle across a suspension, or the node holds itself alive: move it into the children and that awaiting coroutine's parameter.
  A pool destroyed with such children still queued leaks the frame, since the child holds it and it holds the child; a leak, never a use-after-free.

[async-backlog-test.cc](../../tests/thread/async-backlog-test.cc) pins the contract: the frame dies with the drop, and children holding their own state finish on it.
It pins `async_this_node` too: children holding it keep the dropped frame for as long as they run, and no longer.
Keeping a dropped frame alive until its work settles was tried and taken back, 2026-11-08.
It waited on work that may never run, in a pool destroyed with work still queued, and so leaked frames instead.
The open question is [question-cc-async-work-outliving-its-frame](../issues/question-cc-async-work-outliving-its-frame.md).

## Ambient context

One opaque word rides the graph, so code anywhere inside a frame can ask **"which logical task is this work part of?"**.
Two consumers want that.
A test runner attributes a `CHECK` to the right test when tests run concurrently, and a profiler attributes pool time to logical scopes rather than to whichever worker happened to run a node.
cc never learns what is in the word — composition is the tag chain in [`async_ambient.hh`](../../src/clean-core/thread/async_ambient.hh), which is where the API lives.

```cpp
CC_ASYNC_AMBIENT_TAG(my_tag)                          // address-unique, per consumer

cc::async_ambient_scope const s(my_tag(), &my_state); // push; RAII, LIFO
auto* const v = cc::async_ambient_lookup_ptr(my_tag()); // from anywhere inside a frame

// The slot itself is a 64-bit word rather than a pointer, so a consumer storing a VALUE — cc::rec stores a trace id —
// keeps every bit of it on a 32-bit target too.
cc::async_ambient_scope const t(other_tag(), wire_id); // a u64, no pointer involved
auto const id = cc::async_ambient_lookup(other_tag());
```

**Attribution is drive-site.**

> A subtree driven from one scheduler work item is billed entirely to that item's context.
> A node inline-driven inside another node's poll is billed to that node's context, transitively.

A node stores the context only as a **resume token**, so a suspended computation resumes under the context it suspended in.
The token is written **once**, by a thread executing or creating the node — never by one merely waking it.
That exclusion is for correctness, not an optimization.
Without it a shared dependency completing under B would stamp B onto A's private continuation, and propagate through A's whole remaining subgraph.

There are exactly three write sites, all inside the per-node spinlock those paths already take:

| Transition | Where |
|---|---|
| **cold** → scheduled (never `blocked` → scheduled, which is a wake) | `schedule()`, `schedule_on()` |
| running → **blocked** (park) | `poll()`'s park point |
| running → scheduled (yield) | `reschedule_self()` |

The yield site is the easy one to forget: an inline-driven node was never scheduled, so it holds no token, and without that write it comes back off the queue with none.

`poll()` installs the token for the whole poll, and **only if the node has one**.
A node without one falls through and inherits its driver's context — which is what makes the eager depth-first drive pay one install for a 512-node chain rather than 512.
Node creation costs nothing at all: no TLS read, no store, so born-ready, manual and lazy-then-inline-driven nodes never touch the word.

Inheritance is for the INLINE drive alone, and a **dequeued work item is polled at a fresh attribution root** instead.
That is `cc::impl::async_poll_work_item`, which every dequeue site goes through and only a dequeue site may.
The three write sites above are what earn that: a node reaching a queue always carries its own token.
So a null one there means "no context" rather than "inherit whoever dequeued me".

That distinction is invisible on a worker, whose ambient is null anyway, and required by `participate_until_ready`.
A participant parks INSIDE the logical task it is blocked on and steals while parked.
Without the root, every unrelated item it picks up is billed to that task — which a consumer keying off the chain reads as real nesting.
nexus is the one that shows it: its invocation-cycle guard walks the chain, so a stolen test node chained under a blocked test reports a cycle that does not exist.

**Lifetime is safe, not merely checked.**
Links are refcounted and hold their parent strongly, so retaining a head retains the whole chain and a lookup can never reach a freed link.
The arm holds one reference, released in `~async_unresolved` — one site covering resolve-value, resolve-error and cold/parked teardown, so the count is exactly-once by construction.
A **resolved node therefore carries no context at all**, since the token lives in the arm that resolution destroys.

That is what makes **prewarming legal**: work started under a scope that ends before the work does keeps its context alive rather than dangling.
cc deliberately does not assert on it.
A consumer wanting the stricter rule reads `async_ambient_scope::outstanding()` and decides for itself what a leak means.
A test runner in particular wants a reported failure naming the test, not the abort a cc-side assert would give it.

A count says how much still carries a context, not who.
A build with `SC_ASYNC_AMBIENT_TRACE` can watch one link's releases, `cc::async_ambient_watch_releases`, with a hook called on the releasing thread.
Every drop of a link, a child freeing its parent included, goes through `impl::async_ambient_drop`, so the watch misses none.
The hook may run under a node's lock, which is why it should only record; nexus captures a stack there and renders it after the unwatch.
A holder that never releases is not seen by that watch, so the same builds can track a link's holders too, `cc::async_ambient_track_holders`.
A retain or release names its holder: a node's ambient slot, an `async_ambient_handle`, or a child link holding its parent.
From the tracking on, each holder of the link or of a link beneath it is recorded with its acquiring stack, and its release erases it; `cc::async_ambient_tracked_holders` lists what is left.

`cc::async_is_polling()` sits alongside, on the same per-thread block.
It answers whether a **throw from here has somewhere to land**: inside a poll it becomes the node's error, outside one it escapes a worker's thread function and terminates.
That is the question a consumer reporting from arbitrary threads has to answer before it throws, and knowing the ambient context does not answer it.

## Cost

Per-node instruction counts, the ladder that decomposes them, and the pinned disassembly probes behind them live in [benchmarks/async-benchmark](../benchmarks/async-benchmark.md).
The headline, on an i9-12900H: `make_async_manual<int>` created and dropped is **128 instructions, zero locked RMW**.
A fully driven `make_async_lazy<i64>` leaf is **509 instructions, 8 atomics**.
The raw slab alloc + free of the same node class is ~3 ns.
These are a snapshot of where the time goes, not a contract — re-measure before quoting one as fact.

For 64 B of storage plus an alloc *and* a dealloc, that is not alarming.

Three properties of the shape constrain what can be changed:

* **Only the refcount *read* is fused, not the accounting.**
  Strong owners hold **one collective weak count**, and `inc` / `release` each touch a single half.
  Giving every strong owner its own weak count — so one RMW could drop both halves — is **rejected**.
  It releases the weak count *before* `destroy_object` runs, so a racing `weak_ptr` drop can free the storage while teardown is still running user destructors.
  The last strong dropper must release the collective weak **after** `destroy_object` returns, which is why `release_strong` never reports `free` on that path.
  The white-box `fused_refcount` tests pin this.
* **`try_lock_strong` CASes the fused word**, so concurrent *weak* traffic can spuriously fail its loop where it could not before fusing.
  That is the one place fusing genuinely charges something.
* **A non-sole-owner strong drop pays the fast-path load for nothing**, and its `fetch_sub` then needs the line Exclusive after that load brought it in Shared.
  The driven leaf has four such drops — `run_one`, `enqueue`'s by-value parameter, the queue element's destroy, `route_after_schedule` — against one that fires.
  All four are the queue round-trip, so driving a root directly instead of `schedule` → enqueue → pop would remove most of them.


**The park path schedules only `cold` deps**, and must keep doing so.
`schedule()` drags a `blocked` node back to `scheduled` and re-enqueues it, so scheduling a dep that is itself parked makes it re-subscribe and re-park.
Down a chain past the inline depth cap that becomes a re-poll storm — measured at 50x worse than doing nothing.

## Not yet here (follow-ups)

* **Structured/owned children** — a parent frame spawning children with borrow-by-reference lifetime.
  Fork/join today uses regular refcounted `shared_async` children, captured and required by the parent frame.
* **Finer routing within one pool** — today every worker serves all work.
  If per-class routing arrives it belongs on the scheduler, not as bytes on every node.
* **Shared errors** and **heterogeneous-`E` propagation** — the failure channel is typed (`async<T, E>`), but the sugar assumes a single `E` across a graph.
  The default `async_error` also still re-materializes its message on propagation rather than sharing an error payload.
  Cross-`E` bridging and cancellation propagation through a graph are follow-ups.
* **Plain (non-async) arguments** in the variadic dependency form.
* **Immovable `T` through `co_return`** — the coroutine layer moves its result through the promise, so an immovable result stays on the raw-frame emplace API.
* **`async<void>`** — you spell `async<cc::unit>` today.
  That is one corner of a wider question about `void` in the vocabulary types, tracked in [question-cc-regular-void-in-vocabulary-types](../issues/question-cc-regular-void-in-vocabulary-types.md).
* **Deferred teardown** as a built-in — handing a handle to a reclaim thread already works at the user level.
