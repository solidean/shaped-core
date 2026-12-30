#include "async_backlog.hh"

#include <clean-core/common/profiling.hh>
#include <clean-core/common/utility.hh>
#include <clean-core/container/ringbuffer.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/string/format.hh>
#include <clean-core/thread/atomic.hh>
#include <clean-core/thread/mutex.hh>

#include <cstdio> // stderr, for the same reason every other report path here uses it

using namespace cc::primitive_defines;

namespace cc::impl
{
namespace
{
/// A ring this small is compacted whenever it fills, and never below it.
constexpr isize min_compact_size = 32;

/// A compaction visiting at least this many entries is recorded as a scope.
constexpr isize compact_scope_threshold = 1024;
} // namespace

struct async_backlog_entries
{
    cc::ringbuffer<async_node_weak> nodes;

    /// The size at which track_node compacts the whole ring: twice what survived the last compaction.
    isize compact_at = min_compact_size;

    /// What next_settled hands out until it resolves.
    cc::shared_async<cc::unit> next_settled;

    /// next_settled's watchers, held here since an entry is weak; dropped once settled, at the next call.
    cc::vector<cc::shared_async<cc::unit>> watchers;
};

namespace
{
/// The node next_settled hands out, and whether a watcher has resolved it: the first pushes, the rest find it taken.
struct async_backlog_latch
{
    cc::shared_async<cc::unit> node;
    cc::atomic<bool> fired = false;
};
} // namespace

struct async_backlog_state
{
    cc::mutex<async_backlog_entries> entries;
};

namespace
{
enum class entry_status
{
    gone,         // settled, or torn down: nothing left to wait for
    cold,         // alive but unstarted: kept, not waited for
    pending,      // started and unsettled
    tearing_down, // no strong handle left, but dropped before it resolved, and its teardown not yet finished
};

/// `node` is what locking `entry` gave, null once no strong handle is left.
[[nodiscard]] entry_status status_of(async_node_ptr const& node, async_node_weak const& entry)
{
    // A node dropped unresolved still holds its frame's captures and its context until its teardown ends.
    if (node == nullptr)
        return async_teardown_unfinished(entry) ? entry_status::tearing_down : entry_status::gone;
    if (node->is_ready())
        return entry_status::gone;
    return node->is_cold() ? entry_status::cold : entry_status::pending;
}

/// Drops every gone entry, appending the pending nodes to `pinned` and the ones still tearing down to `tearing` when given, and every other handle it locked to `released`.
///
/// Must be called under the entries' lock, and `released` dropped only after it: releasing what may be the last handle
/// runs a node's teardown, which may track into this very backlog.
/// O(entries) under that lock, so a backlog holding a very large number of live entries stalls every tracking thread
/// for the duration — the scope is what makes that visible as frame stutter in a profile.
void compact(async_backlog_entries& entries,
             cc::vector<async_node_ptr>* pinned,
             cc::vector<async_node_weak>* tearing,
             cc::vector<async_node_ptr>& released)
{
    auto const count = entries.nodes.size();
    CC_RECORD_SCOPE_IF(count >= compact_scope_threshold, "cc.async_backlog.compact");

    for (auto i = isize(0); i < count; ++i)
    {
        auto entry = entries.nodes.pop_front();
        auto node = entry.lock();
        auto const status = status_of(node, entry);
        if (status == entry_status::tearing_down && tearing != nullptr)
            tearing->push_back(entry);
        if (status != entry_status::gone)
            entries.nodes.push_back(cc::move(entry));
        if (status == entry_status::pending && pinned != nullptr)
            pinned->push_back(cc::move(node));
        else
            released.push_back(cc::move(node));
    }

    entries.compact_at = cc::max(min_compact_size, 2 * entries.nodes.size());
}
} // namespace
} // namespace cc::impl

namespace
{
/// Every live backlog, so a report can find them all.
///
/// A mutex rather than a lock-free list: construction and destruction are rare by construction — a backlog belongs
/// to a component, not to a piece of work — and nothing on the tracking path touches this.
struct backlog_registry
{
    cc::async_backlog* head = nullptr;
};

cc::mutex<backlog_registry>& backlogs()
{
    // Function-local, so a backlog constructed during dynamic initialization still finds a live registry.
    // Never destroyed, so one destroyed during static destruction still does — a context kept in a static owns one.
    static auto* const registry = new cc::mutex<backlog_registry>();
    return *registry;
}
} // namespace

cc::async_backlog::async_backlog(cc::string_view name)
  : _name(name), _state(cc::make_shared<impl::async_backlog_state>())
{
    backlogs().lock(
        [&](backlog_registry& r)
        {
            _registry_next = r.head;
            if (r.head != nullptr)
                r.head->_registry_prev = this;
            r.head = this;
        });
}

cc::async_backlog::~async_backlog()
{
    backlogs().lock(
        [&](backlog_registry& r)
        {
            if (_registry_prev != nullptr)
                _registry_prev->_registry_next = _registry_next;
            else
                r.head = _registry_next;

            if (_registry_next != nullptr)
                _registry_next->_registry_prev = _registry_prev;
        });
}

bool cc::try_for_each_async_backlog(cc::function_ref<void(cc::async_backlog const&)> f)
{
    // try rather than lock: this runs from a report about a program that has already gone wrong, and a thread that
    // died mid-construction still holds the registry.
    return backlogs().try_lock(
        [&](backlog_registry& r)
        {
            for (auto const* b = r.head; b != nullptr; b = b->_registry_next)
                f(*b);
        });
}

void cc::async_backlog::track_node(async_node_weak node)
{
    // Compacting once the ring doubles past what last survived keeps it within twice its live entries, at O(1)
    // amortised per track, whether or not anyone ever calls settled().
    auto released = cc::vector<async_node_ptr>();
    _state->entries.lock(
        [&](impl::async_backlog_entries& entries)
        {
            entries.nodes.push_back(cc::move(node));
            if (entries.nodes.size() >= entries.compact_at)
                impl::compact(entries, nullptr, nullptr, released);
        });
}

cc::shared_async<cc::unit> cc::async_backlog::settled() const
{
    auto const self = this;
    return settled(cc::span<async_backlog const* const>(&self, 1));
}

cc::shared_async<cc::unit> cc::async_backlog::settled(cc::span<async_backlog const* const> backlogs)
{
    auto states = cc::vector<cc::shared_ptr<impl::async_backlog_state>>();
    states.reserve(backlogs.size());
    for (auto const* const backlog : backlogs)
        states.push_back(backlog->_state);

    // The first round is swept here rather than when the node is awaited, so nothing pending hands back a resolved node.
    // Blocking on that needs no scheduler, which is what lets a teardown with none left call this at all.
    auto pinned = cc::vector<async_node_ptr>();
    auto tearing = cc::vector<async_node_weak>();
    {
        auto released = cc::vector<async_node_ptr>();
        for (auto const& state : states)
            state->entries.lock([&](impl::async_backlog_entries& entries)
                                { impl::compact(entries, &pinned, &tearing, released); });
    }
    if (pinned.empty() && tearing.empty())
        return cc::make_async_from_value(cc::unit{});

    return cc::make_async_lazy<cc::unit>(
        [states = cc::move(states), pinned = cc::move(pinned),
         tearing = cc::move(tearing)](cc::async_context<cc::unit>& actx) mutable -> cc::async_step_status
        {
            while (true)
            {
                // The round in flight waits for everything it pinned, and holds it strongly so a required node outlives the wait.
                auto waiting = false;
                for (auto const& node : pinned)
                    waiting = !actx.require(node) || waiting; // never short-circuit: every dependency must be registered
                if (waiting)
                    return actx.wait_for_dependencies();

                // A teardown has no node left to depend on, and it runs on the thread that dropped the last handle, or on its home.
                // It is short, so the round polls again until it ends; a waiter on that home's thread runs the home meanwhile.
                for (auto const& node : tearing)
                    if (impl::async_teardown_unfinished(node))
                        return actx.yield();

                // The next round is whatever is pending now, which includes work the last round's nodes tracked as they settled.
                // What the sweep drops is released after each lock, for compact's reason.
                auto released = cc::vector<async_node_ptr>();
                for (auto& node : pinned)
                    released.push_back(cc::move(node));
                pinned.clear();
                tearing.clear();

                for (auto const& state : states)
                    state->entries.lock([&](impl::async_backlog_entries& entries)
                                        { impl::compact(entries, &pinned, &tearing, released); });

                if (pinned.empty() && tearing.empty())
                    return actx.success(cc::unit{});
            }
        });
}

cc::shared_async<cc::unit> cc::async_backlog::next_settled()
{
    // A watcher left cold would never fire, and a caller would wait on it for good.
    if (!impl::async_can_schedule_here())
        return cc::make_async_from_value(cc::unit{});

    auto pinned = cc::vector<async_node_ptr>();
    auto released = cc::vector<async_node_ptr>();
    auto settled_watchers = cc::vector<cc::shared_async<cc::unit>>();
    auto fresh = false;
    auto out = _state->entries.lock(
        [&](impl::async_backlog_entries& entries)
        {
            if (entries.next_settled != nullptr && !entries.next_settled->is_ready())
                return entries.next_settled;
            entries.next_settled = {};
            auto watching = cc::vector<cc::shared_async<cc::unit>>();
            for (auto& w : entries.watchers)
                (w->is_ready() ? settled_watchers : watching).push_back(cc::move(w));
            entries.watchers = cc::move(watching);
            impl::compact(entries, &pinned, nullptr, released);
            if (!pinned.empty())
                entries.next_settled = cc::make_async_manual<cc::unit>();
            fresh = true;
            return entries.next_settled;
        });
    if (out == nullptr)
        return cc::make_async_from_value(cc::unit{});
    if (!fresh)
        return out;

    auto const latch = cc::make_shared<impl::async_backlog_latch>();
    latch->node = out;
    auto watchers = cc::vector<cc::shared_async<cc::unit>>();
    for (auto& node : pinned)
        watchers.push_back(cc::make_async_lazy<cc::unit>(
            [node = cc::move(node), latch](cc::async_context<cc::unit>& actx) -> cc::async_step_status
            {
                if (!actx.require(node))
                    return actx.wait_for_dependencies();
                if (!latch->fired.exchange(true))
                    latch->node->push_value(cc::unit{});
                return actx.success(cc::unit{});
            }));
    // Held before any starts, so one that settles at once is still dropped only by a later call.
    _state->entries.lock(
        [&](impl::async_backlog_entries& entries)
        {
            for (auto const& w : watchers)
                entries.watchers.push_back(w);
        });
    for (auto const& w : watchers)
        (void)start(w);
    return out;
}

isize cc::async_backlog::outstanding_count() const
{
    auto released = cc::vector<async_node_ptr>();
    auto const count = _state->entries.lock(
        [&](impl::async_backlog_entries& entries)
        {
            auto pending = isize(0);
            for (auto i = isize(0); i < entries.nodes.size(); ++i)
            {
                auto node = entries.nodes[i].lock();
                auto const status = impl::status_of(node, entries.nodes[i]);
                if (status == impl::entry_status::pending || status == impl::entry_status::tearing_down)
                    ++pending;
                released.push_back(cc::move(node));
            }
            return pending;
        });
    return count;
}

isize cc::async_backlog::tracked_count() const
{
    return _state->entries.lock([](impl::async_backlog_entries const& entries) { return entries.nodes.size(); });
}

void cc::report_async_backlogs(char const* reason) noexcept
{
    std::fputs("\nwork still in flight", stderr);
    if (reason != nullptr)
    {
        std::fputs(" (", stderr);
        std::fputs(reason, stderr);
        std::fputc(')', stderr);
    }
    std::fputc('\n', stderr);

    auto any = false;
    auto const read = cc::try_for_each_async_backlog(
        [&](cc::async_backlog const& b)
        {
            auto const outstanding = b.outstanding_count();
            if (outstanding <= 0)
                return;

            any = true;
            std::fputs("  backlog ", stderr);

            auto const name = b.name();
            if (name.empty())
                std::fputs("<unnamed>", stderr);
            else
                std::fwrite(name.data(), 1, size_t(name.size()), stderr);

            char buffer[64] = {};
            auto const written = cc::format_to(cc::span<char>(buffer), ": {} outstanding", outstanding);
            std::fwrite(buffer, 1, size_t(written), stderr);
            std::fputc('\n', stderr);
        });

    if (!read)
        std::fputs("  <not read; the backlog registry is busy>\n", stderr);
    else if (!any)
        std::fputs("  <no tracked work outstanding; work awaited in the ordinary way is not tracked>\n", stderr);

    std::fflush(stderr);
}

cc::async_backlog& cc::async_abandoned_work()
{
    // never destroyed: abandoned work may still settle while statics are torn down at exit
    static auto* const b = new async_backlog("cc.async.abandoned");
    return *b;
}

void cc::impl::async_track_abandoned(async_node_base* node)
{
    async_node_traits::inc_weak(node);
    async_abandoned_work().track_node(async_node_weak::adopt(node));
}
