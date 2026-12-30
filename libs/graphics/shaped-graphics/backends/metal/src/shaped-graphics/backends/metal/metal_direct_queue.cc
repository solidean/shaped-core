#include "metal_direct_queue.hh"

#include <clean-core/common/utility.hh>

namespace sg::backend::metal
{
void metal_direct_queue::run(cc::unique_function<void()> operation)
{
    _held.lock(
        [&](cc::ringbuffer<entry>& held)
        {
            if (held.empty())
                operation();
            else
                held.push_back({.operation = cc::move(operation)});
        });
}

void metal_direct_queue::hold_until(MTL::SharedEvent* timeline, u64 value)
{
    _held.lock(
        [&](cc::ringbuffer<entry>& held)
        {
            // Read under the lock, so a value reached after this finds the entry when it releases.
            if (held.empty() && timeline->signaledValue() >= value)
                return;
            held.push_back({.timeline = timeline, .value = value});
        });
}

void metal_direct_queue::release_reached()
{
    auto const scope = autorelease_scope();
    _held.lock(
        [&](cc::ringbuffer<entry>& held)
        {
            while (!held.empty())
            {
                auto& first = held.front();
                if (first.timeline != nullptr && first.timeline->signaledValue() < first.value)
                    return;
                if (first.timeline == nullptr)
                    first.operation();
                (void)held.pop_front();
            }
        });
}

bool metal_direct_queue::is_holding()
{
    return _held.lock([](cc::ringbuffer<entry>& held) { return !held.empty(); });
}
} // namespace sg::backend::metal
