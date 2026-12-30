#include <clean-core/common/macros.hh> // CC_HAS_THREADS
#include <clean-core/container/vector.hh>
#include <clean-core/thread/async.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <clean-core/thread/atomic.hh>
#include <clean-core/thread/native_thread.hh>
#include <clean-core/thread/thread.hh>
#include <nexus/test.hh>
#include <shaped-graphics/all.hh>
#include <shaped-shader-library/shader_asset.hh>

#include <type_traits>
#include <utility>

// The test target declares this package itself (sc_add_shader_package in the CMakeLists); generated into the build dir and private to this binary.
#include <nexus/async-test.hh>
#include <sg_test_shaders.hh>

using namespace cc::primitive_defines;

// Render-routine framework tests, backend-agnostic: each is an INVOCABLE_TEST taking a live context, so it runs
// against every backend the binary was built with (see tests/context/context-test.cc for the harness).
//
// Three things are proven here:
//   1. the framework's phase orchestration re-runs init on a reload, but not init_once,
//   2. eviction really drops an instance, and the per-thread acquire cache does not resurrect it, and
//   3. a real routine compiles a compute shader through slib and dispatches it end to end.
//
// **Every test owns its routine type.** A routine instance is per-context and these tests share one context per
// backend, so two tests reaching for the same type would see each other's phase counts — and the one that ran second
// would assert against a routine that was already initialized.
// Tests needing TWO contexts live in routine-contexts-test.cc, which cannot be backend-agnostic for that reason.
// So does any test that must be `singlethreaded`: an invocation cannot give a child a scheduler its driver does not run on.
// An `exclusive` tag does hold here, since the drivers' async invocation takes a child's tags around its run.

namespace
{
// Records how often each phase ran; does no GPU work.
// One per test that counts phases, since the count is per (type, context) and the context is shared.
template <int Tag>
class counting_routine : public sg::render_routine<counting_routine<Tag>>
{
public:
    int once = 0;
    int inits = 0;

protected:
    cc::shared_async<cc::unit> init_once(sg::routine_init_scope) override
    {
        ++once;
        co_return;
    }
    cc::shared_async<cc::unit> init(sg::routine_init_scope) override
    {
        ++inits;
        co_return;
    }
};

using phases_routine = counting_routine<0>;
using evict_routine = counting_routine<1>;

// Like counting_routine, but counted atomically so racing acquires can be checked.
// Per (type, context) like every other counter here, and deliberately NOT static: a routine of this type in another
// context runs its own phases, and a reload signalled between two backends' runs re-runs that instance's `init`.
// Static counters made that other instance's work land in this test's count.
class racing_routine : public sg::render_routine<racing_routine>
{
public:
    cc::atomic<int> once = 0;
    cc::atomic<int> inits = 0;

protected:
    cc::shared_async<cc::unit> init_once(sg::routine_init_scope) override
    {
        ++once;
        co_return;
    }
    // The sleep widens the window a racing second registration would slip through, so the test below actually
    // exercises the single-initialization rule rather than passing because the first thread happened to finish first.
    cc::shared_async<cc::unit> init(sg::routine_init_scope) override
    {
        cc::this_thread_sleep_secs(0.002);
        ++inits;
        co_return;
    }
};

// Counts increments made through acquire_exclusive, deliberately with a PLAIN int rather than an atomic.
// The guard is what must make the read-modify-write exclusive, and an atomic would pass with or without it.
template <int Tag>
class counter_routine : public sg::render_routine<counter_routine<Tag>>
{
public:
    // The tests below tick before racing, so a pending routine here would be the test's bug rather than the guard's.
    static void bump(sg::command_list& cmd)
    {
        auto self = counter_routine::try_acquire_exclusive(cmd);
        CC_ASSERT(self.is_ready(), "tick the routine system before racing this");
        ++self->_count;
    }

    [[nodiscard]] static int count_of(sg::command_list& cmd)
    {
        auto self = counter_routine::try_acquire_exclusive(cmd);
        CC_ASSERT(self.is_ready(), "tick the routine system first");
        return self->_count;
    }

    // Reads the same member through the read-only scope, which only compiles because it does not mutate.
    [[nodiscard]] static int count_via_const(sg::command_list& cmd)
    {
        auto const self = counter_routine::try_acquire(cmd);
        CC_ASSERT(self.is_ready(), "tick the routine system first");
        return self->_count;
    }

private:
    int _count = 0;
};

using guard_routine = counter_routine<0>;
using racing_counter_routine = counter_routine<1>;

// A routine parametrized on a RUNTIME value: the template names the parameter's type, the value is passed at acquire.
// One instance per distinct value, so each sees its own params() and runs its own phases.
class formatted_routine : public sg::render_routine<formatted_routine, sg::pixel_format>
{
public:
    int inits = 0;
    sg::pixel_format seen = sg::pixel_format::undefined;

protected:
    cc::shared_async<cc::unit> init(sg::routine_init_scope) override
    {
        ++inits;
        seen = params();
        co_return;
    }
};

// Its init finishes only once `gate` is pushed, or at once while there is no gate.
// That is how a test holds an initialization in flight for as long as it needs, without waiting for anything to take time.
// Distinct tags rather than parametrizations, so a test does not depend on iteration order within one type being stable.
template <int Tag>
class gated_routine : public sg::render_routine<gated_routine<Tag>>
{
public:
    static inline cc::shared_async<cc::unit> gate;
    bool ran = false;

protected:
    cc::shared_async<cc::unit> init(sg::routine_init_scope) override
    {
        if (gate != nullptr)
            co_await gate;
        ran = true;
        co_return;
    }
};

// The end-to-end routine: owns its pipeline, built in init and dispatched in execute.
// Reached by type — no handle, no registration call.
class pattern_fill_routine : public sg::render_routine<pattern_fill_routine>
{
public:
    static void execute(sg::command_list& cmd, sg::buffer<u32> const& out)
    {
        auto const self = try_acquire(cmd);
        CC_ASSERT(self.is_ready(), "tick the routine system before dispatching this");
        CC_ASSERT(self->_pipeline != nullptr, "pattern_fill routine failed to initialize");

        // Polled, not waited on: init awaited the build, so a ready routine has a ready pipeline.
        auto const* const pipeline = self->_pipeline->try_value();
        CC_ASSERT(pipeline != nullptr && *pipeline != nullptr, "a ready routine must have a built pipeline");

        auto const group = cmd.context().transient.create_binding_group(
            self->_group_layout, {{.name = "gValues", .view = out.as_readwrite_buffer()}});

        cmd.compute.bind_pipeline(**pipeline);
        cmd.compute.bind_group(0, *group);
        cmd.compute.dispatch_threads(out.element_count());
    }

    [[nodiscard]] static bool is_usable(sg::command_list& cmd)
    {
        auto const self = try_acquire(cmd);
        return self.is_ready() && self->_pipeline != nullptr;
    }

protected:
    cc::shared_async<cc::unit> init(sg::routine_init_scope scope) override
    {
        auto& ctx = scope.context();

        auto const shader = sg::test::shaders::pattern_fill.compute.main->acquire(ctx);
        co_await cc::async_settled(shader);
        auto const* const compiled = shader->try_value();
        if (compiled == nullptr)
            co_return; // the context cannot produce a format we can use; is_usable() then reports it

        _group_layout = ctx.cached.acquire_binding_group_layout(compiled->bindings);
        auto const layout
            = ctx.cached.acquire_pipeline_layout(sg::pipeline_layout_description{.groups = {_group_layout}});
        _pipeline = ctx.cached.acquire_compute_pipeline(
            sg::compute_pipeline_description{.shader = *compiled, .layout = layout});
        co_await cc::async_settled(_pipeline);
    }

private:
    sg::binding_group_layout_handle _group_layout;
    sg::async_compute_pipeline _pipeline;
};
} // namespace

ASYNC_INVOCABLE_TEST("sg - try_acquire hands out a read-only scope, try_acquire_exclusive a move-only guard",
                     (sg::context_handle const& ctx),
                     exclusive("sg-reload-generation"))
{
    // A mutable reference creeping back into the unlocked path would silently re-open unguarded writes.
    static_assert(std::is_same_v<decltype(guard_routine::try_acquire(std::declval<sg::command_list&>())),
                                 sg::routine_scope<guard_routine>>);
    static_assert(std::is_same_v<decltype(guard_routine::try_acquire_exclusive(std::declval<sg::command_list&>())),
                                 sg::routine_guard<guard_routine>>);
    // Both are move-only: a copy would be a second holder of a lock, or of a readiness that was true when it was taken.
    static_assert(!std::is_copy_constructible_v<sg::routine_guard<guard_routine>>);
    static_assert(!std::is_copy_constructible_v<sg::routine_scope<guard_routine>>);

    REQUIRE(ctx != nullptr);
    auto cmd = ctx->create_command_list();

    // Registered by asking, brought up by the tick — the helpers below assert readiness rather than waiting for it.
    (void)guard_routine::try_acquire(*cmd);
    (void)co_await ctx->routines.idle_completion();

    // Both entry points reach the one per-context instance — a write through the guard is what the read-only scope then sees.
    auto const before = guard_routine::count_of(*cmd);
    guard_routine::bump(*cmd);
    CHECK(guard_routine::count_of(*cmd) == before + 1);
    CHECK(guard_routine::count_via_const(*cmd) == before + 1);

    ctx->drop_command_list(cc::move(cmd));
}

ASYNC_INVOCABLE_TEST("sg - routine phases run once, then re-run init on a reload",
                     (sg::context_handle const& ctx),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx != nullptr);
    auto cmd = ctx->create_command_list();

    // Asking registers it; the TICK is what runs the phases.
    (void)phases_routine::try_acquire(*cmd);
    (void)co_await ctx->routines.idle_completion();

    auto const first = phases_routine::try_acquire(*cmd);
    REQUIRE(first.is_ready());
    CHECK(first->once == 1);
    CHECK(first->inits == 1);

    // A second tick at the same generation changes nothing (same per-context instance).
    (void)co_await ctx->routines.idle_completion();
    CHECK(first->once == 1);
    CHECK(first->inits == 1);

    // A reload bumps the global generation: init re-runs, init_once does not.
    sg::signal_reload();
    (void)co_await ctx->routines.idle_completion();
    CHECK(first->once == 1);
    CHECK(first->inits == 2);

    ctx->drop_command_list(cc::move(cmd));
}

ASYNC_INVOCABLE_TEST("sg - evicting a routine drops its instance (the acquire cache does not resurrect it)",
                     (sg::context_handle const& ctx),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx != nullptr);
    auto cmd = ctx->create_command_list();

    (void)evict_routine::try_acquire(*cmd);
    (void)co_await ctx->routines.idle_completion();
    auto const first = evict_routine::try_acquire(*cmd);
    REQUIRE(first.is_ready());
    CHECK(first->once == 1);

    // Drive the first instance's init count to 2, so it is distinguishable from a fresh one.
    sg::signal_reload();
    (void)co_await ctx->routines.idle_completion();
    CHECK(first->inits == 2);

    evict_routine::evict(*ctx);

    // A fresh instance, built from scratch: every phase back at 1.
    // A cached slot that survived the eviction would instead hand back the old object (inits == 2) — or worse, a freed one.
    (void)evict_routine::try_acquire(*cmd);
    (void)co_await ctx->routines.idle_completion();
    auto const second = evict_routine::try_acquire(*cmd);
    REQUIRE(second.is_ready());
    CHECK(second->once == 1);
    CHECK(second->inits == 1);

    ctx->drop_command_list(cc::move(cmd));
}

ASYNC_INVOCABLE_TEST("sg - a routine compiles a shader and dispatches it end to end",
                     (sg::context_handle const& ctx),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx != nullptr);

    constexpr int count = 256; // a multiple of the shader's 64-thread workgroup
    auto const out
        = ctx->persistent.create_buffer<u32>(count, sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src);
    REQUIRE(out.raw() != nullptr);

    // Dispatch and read back in ONE list: sg infers the barrier between them.
    auto cmd = ctx->create_command_list();
    if (!pattern_fill_routine::is_usable(*cmd))
    {
        ctx->drop_command_list(cc::move(cmd));
        SKIP("no HLSL compiler reaches a format this context accepts");
    }

    pattern_fill_routine::execute(*cmd, out);
    auto const future = cmd->download.data_from_buffer(out);
    ctx->submit_command_list(cc::move(cmd));

    auto const data = co_await future.data();
    REQUIRE(data.size() == isize(count));
    for (int i = 0; i < count; ++i)
        CHECK(data[i] == u32(i) * 3u + 7u);
}

// Gated on CC_HAS_THREADS: a single-threaded build (SC_THREADS=OFF, the WASM/no-threads mode) compiles cc::mutex with no mutex member and no locking at all,
// because nothing in such a build is supposed to contend.
// Threads started there run one after another on the calling thread, so they would prove nothing about the guard.
#if CC_HAS_THREADS

// Registration races; initialization does not.
//
// This test used to race the PHASE ENGINE, because acquire ran the phases on whichever thread got there first.
// It cannot any more -- only the tick runs them.
// What is left to race is the registry: many threads asking for a routine that does not exist yet must produce one
// instance rather than eight, and the phases must still run once over it.
ASYNC_INVOCABLE_TEST("sg - concurrent first acquires register one instance, and the tick initializes it once",
                     (sg::context_handle const& ctx),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx != nullptr);

    // The exclusion tag is what makes `inits == 1` meaningful.
    // sg::reload_generation() is process-global, and a concurrent sg::signal_reload() elsewhere would legitimately re-run the phases here.
    // The tag is honoured because the drivers' async invocation takes it around this test's run.
    //
    // The counters are per instance, so this test reads its OWN context's, and the eviction is what makes them start at zero.
    racing_routine::evict(*ctx);

    constexpr auto thread_count = 8;
    auto threads = cc::vector<cc::native_thread>::create_with_capacity(thread_count);

    cc::atomic<int> ready = 0;
    for (auto i = 0; i < thread_count; ++i)
        threads.push_back(cc::native_thread::start(
            [&]
            {
                // Line the threads up so they reach the registry together, not one after another.
                auto cmd = ctx->create_command_list();
                ++ready;
                while (ready.load() < thread_count)
                    cc::this_thread_yield();
                // No CHECK here: a check on a spawned thread is not attributed to the running test, and what is being
                // proven is the aggregate below rather than anything one thread sees.
                (void)racing_routine::try_acquire(*cmd);
                ctx->drop_command_list(cc::move(cmd));
            }));

    for (auto& t : threads)
        t.join();

    // Eight racing registrations, one instance, and the phases run over it exactly once.
    auto cmd = ctx->create_command_list();
    CHECK(!racing_routine::try_acquire(*cmd).is_ready()); // registered, and nothing has ticked yet

    (void)co_await ctx->routines.idle_completion();

    auto const self = racing_routine::try_acquire(*cmd);
    REQUIRE(self.is_ready());
    CHECK(self->once.load() == 1);
    CHECK(self->inits.load() == 1);
    ctx->drop_command_list(cc::move(cmd));
}

// Holds sg-reload-generation too: a reload another test signals re-runs this routine's init and resets the count.
ASYNC_INVOCABLE_TEST("sg - try_acquire_exclusive serializes concurrent access to a routine's own state",
                     (sg::context_handle const& ctx),
                     exclusive("sg-reload-generation"))
{
    // Unguarded, the plain-int increment races and the total lands below the expected count.
    REQUIRE(ctx != nullptr);

    constexpr auto thread_count = 8;
    constexpr auto bumps_per_thread = 2000;

    auto probe = ctx->create_command_list();
    (void)racing_counter_routine::try_acquire(*probe);
    (void)co_await ctx->routines.idle_completion();
    auto const before = racing_counter_routine::count_of(*probe);
    ctx->drop_command_list(cc::move(probe));

    auto threads = cc::vector<cc::native_thread>::create_with_capacity(thread_count);
    cc::atomic<int> ready = 0;

    for (auto i = 0; i < thread_count; ++i)
        threads.push_back(cc::native_thread::start(
            [&]
            {
                // Each thread records against its own command list, which is the situation the guard is for.
                auto cmd = ctx->create_command_list();

                ++ready;
                while (ready.load() < thread_count)
                    cc::this_thread_yield();

                for (auto n = 0; n < bumps_per_thread; ++n)
                    racing_counter_routine::bump(*cmd);

                ctx->drop_command_list(cc::move(cmd));
            }));

    for (auto& t : threads)
        t.join();

    auto cmd = ctx->create_command_list();
    CHECK(racing_counter_routine::count_of(*cmd) == before + thread_count * bumps_per_thread);
    ctx->drop_command_list(cc::move(cmd));
}

#endif // CC_HAS_THREADS


// A parametrized routine is one instance per distinct parameter value, and each instance knows which value it is for.
// Serving one instance for two values would mean a pipeline built for the wrong format -- wrong output rather than
// slow output, which is why the parameter is part of the registry key rather than something execute() re-checks.
// Holds sg-reload-generation for the same reason as the concurrent-acquire test.
// `inits == 1` is only meaningful while no other test signals a process-wide reload.
// The tag is honoured because the drivers' async invocation takes it around this test's run.
ASYNC_INVOCABLE_TEST("sg - a parametrized routine has one instance per parameter value",
                     (sg::context_handle const& ctx),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx != nullptr);
    auto cmd = ctx->create_command_list();

    (void)formatted_routine::try_acquire(*cmd, sg::pixel_format::rgba8_unorm);
    (void)formatted_routine::try_acquire(*cmd, sg::pixel_format::bgra8_unorm);
    (void)co_await ctx->routines.idle_completion();

    auto const rgba = formatted_routine::try_acquire(*cmd, sg::pixel_format::rgba8_unorm);
    auto const bgra = formatted_routine::try_acquire(*cmd, sg::pixel_format::bgra8_unorm);
    REQUIRE(rgba.is_ready());
    REQUIRE(bgra.is_ready());

    CHECK(&*rgba != &*bgra);
    CHECK(rgba->seen == sg::pixel_format::rgba8_unorm);
    CHECK(bgra->seen == sg::pixel_format::bgra8_unorm);
    CHECK(rgba->params() == sg::pixel_format::rgba8_unorm);

    // Asking again hands back the same instance rather than building a third.
    // The per-thread acquire memo matches on the parameter hash too, so alternating between two values must not
    // keep serving whichever was cached last.
    CHECK(&*formatted_routine::try_acquire(*cmd, sg::pixel_format::rgba8_unorm) == &*rgba);
    CHECK(&*formatted_routine::try_acquire(*cmd, sg::pixel_format::bgra8_unorm) == &*bgra);
    CHECK(rgba->inits == 1);
    CHECK(bgra->inits == 1);

    // evict() takes the parameter, so it drops one instance and leaves the other alone.
    formatted_routine::evict(*ctx, sg::pixel_format::rgba8_unorm);
    CHECK(formatted_routine::try_acquire(*cmd, sg::pixel_format::bgra8_unorm)->inits == 1);

    // The evicted one is gone, so asking registers a fresh instance that the next tick builds from scratch.
    CHECK(formatted_routine::try_acquire(*cmd, sg::pixel_format::rgba8_unorm).is_pending());
    (void)co_await ctx->routines.idle_completion();
    CHECK(formatted_routine::try_acquire(*cmd, sg::pixel_format::rgba8_unorm)->inits == 1);

    formatted_routine::evict_all(*ctx);
    ctx->drop_command_list(cc::move(cmd));
}


// prewarm registers a routine; the TICK is what brings it up.
// Those were the same call before, so a caller who still expects prewarm to initialize now gets a routine that is
// registered and not ready -- which is what the tick's diagnostic is for, once acquire stops initializing on demand.
//
// Exclusive on the same tag as the phase-counting tests: a tick initializes EVERY registered routine in the context,
// so it would otherwise land in the middle of another test's counts.
INVOCABLE_TEST("sg - prewarm registers a routine and the tick brings it up",
               (sg::context_handle const& ctx),
               exclusive("sg-reload-generation"))
{
    REQUIRE(ctx != nullptr);

    using prewarmed = gated_routine<0>;
    prewarmed::evict(*ctx);

    prewarmed::prewarm(*ctx);

    // A context that cannot block leaves a tick once nothing progresses within it, and a phase on a pool worker is exactly that.
    // So there the routine comes up over however many ticks it takes, which is what a frame loop sees.
    auto first = ctx->routines.tick();
    if (ctx->execution() == sg::execution_model::never_block)
    {
        auto initialized = first.initialized;
        while (!first.is_idle())
        {
            first = ctx->routines.tick();
            initialized += first.initialized;
        }
        first.initialized = initialized;
    }
    CHECK(first.initialized >= 1);

    // Everything registered is up, so a second tick has nothing to do and says so.
    auto const second = ctx->routines.tick();
    CHECK(second.initialized == 0);
    CHECK(second.is_idle());

    auto cmd = ctx->create_command_list();
    auto const up = prewarmed::try_acquire(*cmd);
    REQUIRE(up.is_ready());
    CHECK(up->ran);
    ctx->drop_command_list(cc::move(cmd));

    prewarmed::evict(*ctx);
}

// An idle registry's idle_completion is ready when asked, with nothing ticked.
// A synchronous test on an unthreaded build waits on it from inside the device's home, which cannot run a node homed there.
// So waiting on a registry with nothing to do must never need the device: it deadlocked every such test on webgpu.
INVOCABLE_TEST("sg - an idle registry's idle_completion is ready when asked",
               (sg::context_handle const& ctx),
               exclusive("sg-reload-generation"))
{
    REQUIRE(ctx != nullptr);

    using idle = gated_routine<0>;
    idle::evict(*ctx);
    CHECK(ctx->routines.idle_completion()->is_ready());

    // one registered and pending is not idle, and once it is up, the registry is again
    idle::prewarm(*ctx);
    CHECK(!ctx->routines.idle_completion()->is_ready());
    while (!ctx->routines.tick().is_idle())
    {
    }
    CHECK(ctx->routines.idle_completion()->is_ready());

    idle::evict(*ctx);
}

// The budget bounds how long the TICK spends driving, not how long an initialization takes.
// A tick whose budget runs out returns with its phases still in flight, and a later tick collects them.
// Both halves are arranged rather than timed: the injected clock spends the budget within one pass, and the gate keeps
// the phases in flight until the test opens it.
ASYNC_INVOCABLE_TEST("sg - a tick stops at its budget and leaves the rest pending",
                     (sg::context_handle const& ctx),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx != nullptr);

    using first_slow = gated_routine<1>;
    using second_slow = gated_routine<2>;

    // Bring everything else up, so the only pending routines are the two below.
    (void)co_await ctx->routines.idle_completion();

    first_slow::evict(*ctx);
    second_slow::evict(*ctx);
    auto const gate = cc::make_async_manual<cc::unit>();
    first_slow::gate = gate;
    second_slow::gate = gate;
    first_slow::prewarm(*ctx);
    second_slow::prewarm(*ctx);

    // Each reading advances half the budget, so the tick gets one pass before the budget is spent.
    auto const bounded = ctx->routines.tick({
        .budget_secs = 1.0,
        .clock_seconds =
            []
        {
            static auto now = 0.0;
            return now += 0.5;
        },
    });
    // A context that cannot block may leave before the budget is spent, since nothing progresses while the gate is shut.
    if (ctx->execution() == sg::execution_model::may_block)
        CHECK(bounded.budget_exhausted);
    CHECK(!bounded.is_idle());

    // The work the bounded tick started is still in flight; opening the gate and ticking again is what collects it.
    gate->push_value(cc::unit{});
    auto const rest = co_await ctx->routines.idle_completion();
    CHECK(rest.is_idle());
    CHECK(first_slow::try_acquire(*ctx)->ran);
    CHECK(second_slow::try_acquire(*ctx)->ran);

    first_slow::gate = {};
    second_slow::gate = {};
    first_slow::evict(*ctx);
    second_slow::evict(*ctx);
}

// What a declined frame paces on: it waits while a phase runs, and settles once that phase does.
ASYNC_INVOCABLE_TEST("sg - progress settles once a running phase does, and not before",
                     (sg::context_handle const& ctx),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx != nullptr);

    using held = gated_routine<4>;
    (void)co_await ctx->routines.idle_completion();
    co_await cc::async_settled(ctx->backlog.settled());
    CHECK(ctx->routines.progress()->is_ready()); // nothing running, so only a tick could move anything

    held::evict(*ctx);
    auto const gate = cc::make_async_manual<cc::unit>();
    held::gate = gate;
    held::prewarm(*ctx);
    // init_once is a no-op, so a few ticks bring it to init, which parks on the gate.
    // Budgeted on an injected clock, since an unbounded tick drives until nothing is pending, which the gate prevents.
    for (auto i = 0; i < 4; ++i)
        (void)ctx->routines.tick({
            .budget_secs = 1.0,
            .clock_seconds =
                []
            {
                static auto now = 0.0;
                return now += 0.5;
            },
        });

    auto const progress = ctx->routines.progress();
    CHECK(!progress->is_ready());
    CHECK(ctx->routines.progress() == progress);

    gate->push_value(cc::unit{});
    co_await cc::async_settled(progress);
    CHECK(held::try_acquire(*ctx).is_pending()); // settled, and the next tick collects it
    auto const rest = co_await ctx->routines.idle_completion();
    CHECK(rest.is_idle());
    CHECK(held::try_acquire(*ctx)->ran);

    held::gate = {};
    held::evict(*ctx);
}

// try_acquire REPORTS; it never initializes.
// A routine nothing has ticked reads as pending rather than quietly bringing itself up on the frame path, which is the
// whole difference between the two entry points.
ASYNC_INVOCABLE_TEST("sg - try_acquire reports readiness without initializing",
                     (sg::context_handle const& ctx),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx != nullptr);

    using reported = gated_routine<3>;
    reported::evict(*ctx);

    // Asking is enough to register it, so the next tick brings it up -- but asking did not bring it up.
    auto const pending = reported::try_acquire(*ctx);
    CHECK(pending.is_pending());
    CHECK(!pending.is_ready());
    CHECK(!pending.is_failed());

    (void)co_await ctx->routines.idle_completion();

    auto const ready = reported::try_acquire(*ctx);
    CHECK(ready.is_ready());
    CHECK(ready->ran);

    // The exclusive form reports the same thing, and holds the lock while doing it.
    auto guard = reported::try_acquire_exclusive(*ctx);
    CHECK(guard.is_ready());
    CHECK(guard->ran);

    reported::evict(*ctx);
}

namespace
{
// A dependency chain: chained_leaf <- chained_middle <- chained_top.
// The token is minted during init and redeemed through the scope, which is what makes "valid while the holder is
// acquired" a compile-time property rather than a runtime check.
class chained_leaf : public sg::render_routine<chained_leaf>
{
public:
    int value = 0;

protected:
    cc::shared_async<cc::unit> init(sg::routine_init_scope) override
    {
        value = 7;
        co_return;
    }
};

class chained_middle : public sg::render_routine<chained_middle>
{
public:
    [[nodiscard]] int leaf_value(sg::routine_scope<chained_middle> const& self) const
    {
        return self.acquire(_leaf).value;
    }

protected:
    cc::shared_async<cc::unit> init(sg::routine_init_scope scope) override
    {
        _leaf = depend_on<chained_leaf>(scope.context());
        co_return;
    }

private:
    sg::routine_dependency<chained_leaf, sg::routine_no_params> _leaf;
};

class chained_top : public sg::render_routine<chained_top>
{
protected:
    cc::shared_async<cc::unit> init(sg::routine_init_scope scope) override
    {
        _middle = depend_on<chained_middle>(scope.context());
        co_return;
    }

private:
    sg::routine_dependency<chained_middle, sg::routine_no_params> _middle;
};
} // namespace

// A holder is not ready until its whole subtree is, which is what makes redeeming a token inside it infallible.
// Without the fold, `top` would report ready while the leaf it transitively needs had never run.
ASYNC_INVOCABLE_TEST("sg - a routine is not ready until its dependencies are",
                     (sg::context_handle const& ctx),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx != nullptr);
    chained_top::evict(*ctx);
    chained_middle::evict(*ctx);
    chained_leaf::evict(*ctx);

    // Registers top; its init has not run, so the edges do not exist yet either.
    CHECK(chained_top::try_acquire(*ctx).is_pending());

    (void)co_await ctx->routines.idle_completion();

    auto const top = chained_top::try_acquire(*ctx);
    CHECK(top.is_ready());

    // The middle reaches the leaf through the token, never by acquiring it again.
    auto const middle = chained_middle::try_acquire(*ctx);
    REQUIRE(middle.is_ready());
    CHECK(middle->leaf_value(middle) == 7);

    chained_top::evict(*ctx);
    chained_middle::evict(*ctx);
    chained_leaf::evict(*ctx);
}

namespace
{
// A routine whose init cannot succeed.
// It stands in for a shader that was never good — the first compile failing, or no compiler reaching a format this
// context accepts.
// A failed RELOAD is not this: slib keeps the last shader that compiled.
class broken_routine : public sg::render_routine<broken_routine>
{
protected:
    cc::shared_async<cc::unit> init(sg::routine_init_scope scope) override
    {
        fail_init(scope);
        co_return;
    }
};
} // namespace

// "Still compiling" and "will never compile" have to be different answers.
// Collapsed into one, a routine with a broken shader reads as pending forever: every caller keeps skipping it, no
// frame ever looks wrong enough to investigate, and nothing anywhere says why.
ASYNC_INVOCABLE_TEST("sg - a routine whose init fails reports failed, not pending",
                     (sg::context_handle const& ctx),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx != nullptr);
    broken_routine::evict(*ctx);

    CHECK(broken_routine::try_acquire(*ctx).is_pending()); // registered, not yet attempted

    (void)co_await ctx->routines.idle_completion();

    auto const failed = broken_routine::try_acquire(*ctx);
    CHECK(failed.is_failed());
    CHECK(!failed.is_ready());
    CHECK(!failed.is_pending());

    // A reload is a fresh verdict: the phases run again and get another chance to compile.
    // (This one fails again, so it is the re-attempt that is being checked, not the outcome.)
    sg::signal_reload();
    (void)co_await ctx->routines.idle_completion();
    CHECK(broken_routine::try_acquire(*ctx).is_failed());

    broken_routine::evict(*ctx);
}

namespace
{
/// Ends its init in an error rather than through fail_init, as a phase does when something it calls refuses, and counts its runs.
class erroring_routine : public sg::render_routine<erroring_routine>
{
public:
    static inline cc::atomic<int> runs = 0;

protected:
    cc::shared_async<cc::unit> init(sg::routine_init_scope) override
    {
        runs.fetch_add(1);
        co_await cc::make_async_from_error<cc::unit>(cc::async_error::make_error(cc::any_error("this phase refuses")));
    }
};

/// Fails in init_once, so init must never run, and counts both.
class once_failing_routine : public sg::render_routine<once_failing_routine>
{
public:
    static inline cc::atomic<int> once_runs = 0;
    static inline cc::atomic<int> init_runs = 0;

protected:
    cc::shared_async<cc::unit> init_once(sg::routine_init_scope scope) override
    {
        once_runs.fetch_add(1);
        fail_init(scope);
        co_return;
    }

    cc::shared_async<cc::unit> init(sg::routine_init_scope) override
    {
        init_runs.fetch_add(1);
        co_return;
    }
};

/// Fails in init_once once `gate` opens, which a test holds shut across a reload.
class gated_once_failing_routine : public sg::render_routine<gated_once_failing_routine>
{
public:
    static inline cc::atomic<int> once_runs = 0;
    static inline cc::shared_async<cc::unit> gate;

protected:
    cc::shared_async<cc::unit> init_once(sg::routine_init_scope scope) override
    {
        once_runs.fetch_add(1);
        co_await gate;
        fail_init(scope);
    }
};

/// Keeps its first run's scope, so a test can fail that run once a reload has replaced it.
class stale_failing_routine : public sg::render_routine<stale_failing_routine>
{
public:
    static inline cc::atomic<int> runs = 0;
    static inline stale_failing_routine* first_instance = nullptr;
    static inline cc::optional<sg::routine_init_scope> first_scope;

    /// What a phase of the first run does when it fails late, after the run that replaced it began.
    static void fail_first_run() { first_instance->fail_init(first_scope.value()); }

protected:
    cc::shared_async<cc::unit> init(sg::routine_init_scope scope) override
    {
        if (runs.fetch_add(1) == 0)
        {
            first_instance = this;
            first_scope = scope;
        }
        co_return;
    }
};

/// Cancelled by something other than a reload, and counts its runs.
class cancelled_routine : public sg::render_routine<cancelled_routine>
{
public:
    static inline cc::atomic<int> runs = 0;

protected:
    cc::shared_async<cc::unit> init(sg::routine_init_scope) override
    {
        runs.fetch_add(1);
        co_await cc::make_async_from_error<cc::unit>(cc::async_error::make_cancelled());
    }
};

/// One tick held to a few passes by an injected clock, so a phase restarted on every pass shows up as runs rather than as a tick that never ends.
sg::routine_tick_result bounded_tick(sg::context& ctx)
{
    return ctx.routines.tick({
        .budget_secs = 1.0,
        .clock_seconds =
            []
        {
            static auto now = 0.0;
            return now += 0.25;
        },
    });
}

/// Bounded ticks until `done` holds, at most `max_ticks` of them; whether it held.
template <class F>
bool tick_until(sg::context& ctx, F&& done, int max_ticks = 10000)
{
    for (auto i = 0; i < max_ticks; ++i)
    {
        if (done())
            return true;
        (void)bounded_tick(ctx);
    }
    return done();
}
} // namespace

// A phase that ends in an error has failed at this generation, and only a reload runs it again.
// Restarting it instead is a loop inside the tick: it froze a browser's page, and on a last-in-first-out phase queue the
// restart starved every other routine's phase beneath it.
ASYNC_INVOCABLE_TEST("sg - a routine whose init ends in an error runs once, and only a reload runs it again",
                     (sg::context_handle const& ctx),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx != nullptr);
    erroring_routine::evict(*ctx);
    erroring_routine::runs.store(0);

    CHECK(erroring_routine::try_acquire(*ctx).is_pending());
    REQUIRE(tick_until(*ctx, [&] { return erroring_routine::try_acquire(*ctx).is_failed(); }));
    for (auto i = 0; i < 4; ++i)
        (void)bounded_tick(*ctx);
    CHECK(erroring_routine::try_acquire(*ctx).is_failed());
    REQUIRE(erroring_routine::runs.load() == 1);

    sg::signal_reload();
    (void)co_await ctx->routines.idle_completion();
    CHECK(erroring_routine::try_acquire(*ctx).is_failed());
    CHECK(erroring_routine::runs.load() == 2);

    erroring_routine::evict(*ctx);
}

// fail_init in init_once is a failure like any other: init does not run over it, and a reload tries init_once again.
ASYNC_INVOCABLE_TEST("sg - a routine failing in init_once stays failed, and a reload runs init_once again",
                     (sg::context_handle const& ctx),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx != nullptr);
    once_failing_routine::evict(*ctx);
    once_failing_routine::once_runs.store(0);
    once_failing_routine::init_runs.store(0);

    CHECK(once_failing_routine::try_acquire(*ctx).is_pending());
    REQUIRE(tick_until(*ctx, [&] { return once_failing_routine::try_acquire(*ctx).is_failed(); }));
    for (auto i = 0; i < 4; ++i)
        (void)bounded_tick(*ctx);
    CHECK(once_failing_routine::try_acquire(*ctx).is_failed());
    CHECK(once_failing_routine::once_runs.load() == 1);
    REQUIRE(once_failing_routine::init_runs.load() == 0);

    sg::signal_reload();
    (void)co_await ctx->routines.idle_completion();
    CHECK(once_failing_routine::try_acquire(*ctx).is_failed());
    CHECK(once_failing_routine::once_runs.load() == 2);
    CHECK(once_failing_routine::init_runs.load() == 0);

    once_failing_routine::evict(*ctx);
}

// init_once is never cancelled, so one started before a reload can fail after it.
// That failure belongs to the old generation: the routine is pending at the new one, and init_once runs again there.
ASYNC_INVOCABLE_TEST("sg - an init_once failing after a reload is the old generation's verdict, not the new one's",
                     (sg::context_handle const& ctx),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx != nullptr);
    gated_once_failing_routine::evict(*ctx);
    gated_once_failing_routine::once_runs.store(0);
    auto const gate = cc::make_async_manual<cc::unit>();
    gated_once_failing_routine::gate = gate;

    gated_once_failing_routine::prewarm(*ctx);
    REQUIRE(tick_until(*ctx, [] { return gated_once_failing_routine::once_runs.load() == 1; }));

    sg::signal_reload();
    gate->push_value(cc::unit{});

    // The first run settles at the new generation; one idle_completion must go on to a second run rather than stop at a stale failure.
    (void)co_await ctx->routines.idle_completion();
    CHECK(gated_once_failing_routine::once_runs.load() == 2);
    CHECK(gated_once_failing_routine::try_acquire(*ctx).is_failed());

    gated_once_failing_routine::gate = {};
    gated_once_failing_routine::evict(*ctx);
}

// A phase of a run a reload replaced can still be running, and its failure is its own: the run that replaced it stays ready.
ASYNC_INVOCABLE_TEST("sg - an init a reload replaced fails only itself, not the run that replaced it",
                     (sg::context_handle const& ctx),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx != nullptr);
    stale_failing_routine::evict(*ctx);
    stale_failing_routine::runs.store(0);

    stale_failing_routine::prewarm(*ctx);
    (void)co_await ctx->routines.idle_completion();
    REQUIRE(stale_failing_routine::try_acquire(*ctx).is_ready());

    sg::signal_reload();
    (void)co_await ctx->routines.idle_completion();
    CHECK(stale_failing_routine::runs.load() == 2);
    REQUIRE(stale_failing_routine::try_acquire(*ctx).is_ready());

    stale_failing_routine::fail_first_run();
    CHECK(stale_failing_routine::try_acquire(*ctx).is_ready());

    stale_failing_routine::first_scope = {};
    stale_failing_routine::first_instance = nullptr;
    stale_failing_routine::evict(*ctx);
}

// Cancelled with no reload behind it, nothing would ever end the restarts, so it is a failure at this generation.
ASYNC_INVOCABLE_TEST("sg - a routine cancelled at its own generation is not restarted",
                     (sg::context_handle const& ctx),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx != nullptr);
    cancelled_routine::evict(*ctx);
    cancelled_routine::runs.store(0);

    CHECK(cancelled_routine::try_acquire(*ctx).is_pending());
    // Ticked from the test's own frame, as sv::viewer::begin_frame ticks: the phase ends cancelled, and that must not reach this frame.
    auto const ticked = tick_until(*ctx, [&] { return cancelled_routine::try_acquire(*ctx).is_failed(); });
    for (auto i = 0; i < 4; ++i)
        (void)bounded_tick(*ctx);
    REQUIRE(ticked);
    CHECK(cancelled_routine::try_acquire(*ctx).is_failed());
    CHECK(cancelled_routine::runs.load() == 1);

    (void)co_await ctx->routines.idle_completion();
    cancelled_routine::evict(*ctx);
}
