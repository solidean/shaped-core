# Migrating from the standard library

What you would write with `std::`, and what clean-core has instead — one mapping per line, the familiar spelling on the left.
It exists for the search you were about to run: grep for the `std::` name you know, and the line it lands on names ours.
An API that looks missing is usually here under another name, or deliberately absent with its replacement named.
The [cheat sheet](../cheat-sheet.md) is the full API; this file only maps.
Back to [docs](_index.md).

## std::vector → cc::vector

`#include <clean-core/container/vector.hh>`.
Sizes and indices are `isize`, signed, never `size_t`; positions are indices, never iterators.

```cpp
std::vector<T> v;                        -> cc::vector<T> v;
std::vector<T> v(n);                     -> auto v = cc::vector<T>::create_defaulted(n);
std::vector<T> v(n, x);                  -> auto v = cc::vector<T>::create_filled(n, x);
std::vector<T> v(first, last);           -> auto v = cc::vector<T>::create_copy_of(span);
std::vector<T> v = {a, b, c};            -> cc::vector<T> v = {a, b, c};           // same
v.reserve(n);                            -> v.reserve(n);  v.reserve_exact(n);
v.push_back(x);  v.emplace_back(...);    -> same;  push_back_stable(x) asserts capacity instead of growing
v.insert(v.end(), first, last);          -> v.push_back_range(rng);
v.insert(it, x);  v.emplace(it, ...);    -> v.insert_at(i, x);  v.emplace_at(i, ...);     // i == size() appends
v.insert(it, first, last);               -> v.insert_range_at(i, rng);            // -> cc::span of what landed
v.pop_back();  (void)                    -> v.remove_back();                      // cc's v.pop_back() RETURNS the element
v.erase(it);                             -> v.remove_at(i);  v.remove_at_unordered(i);    // unordered: O(1), swaps in the last
v.erase(first, last);                    -> v.remove_from_to(start, end);  v.remove_at_range({.offset = i, .size = n});
x = std::move(v[i]); v.erase(v.begin() + i); -> auto x = v.pop_at(i);  v.pop_at_unordered(i);
std::erase(v, x);                        -> v.remove_all_value(x);                // -> isize removed
std::erase_if(v, pred);                  -> v.remove_all_where(pred);             // -> isize removed
v.erase(std::remove_if(...), v.end());   -> v.remove_all_where(pred);             // no erase-remove idiom
erase the first / last match             -> v.remove_first_value(x);  v.remove_last_where(pred);  (and the other pairs)
keep only the matches                    -> v.retain_all_where(pred);
v.resize(n);                             -> v.resize_to_defaulted(n);  v.resize_down_to(n) when only shrinking
v.resize(n, x);                          -> v.resize_to_filled(n, x);
v.resize(n) for trivial T, no zeroing    -> v.resize_to_uninitialized(n);
v.assign(n, x);                          -> v.clear_resize_to_filled(n, x);
v.at(i);                                 -> v[i];                                 // asserts in range; nothing throws
v.size();  v.empty();  v.capacity();     -> same, size() is isize
v.front();  v.back();  v.data();         -> same
v.clear();  v.shrink_to_fit();           -> same
v.begin();  v.end();                     -> same, raw pointers
v.rbegin();  v.rend();                   -> v.values().reversed()
std::find(v.begin(), v.end(), x) != v.end() -> v.contains(x);
std::find(...) - v.begin();              -> v.values().index_of(pred);           // -> cc::optional<isize>
std::find_if(v.begin(), v.end(), pred);  -> v.values().find(pred);               // -> pointer or nullptr
std::count_if(...);  std::any_of(...);   -> v.values().count_if(pred);  v.values().any(pred);  .all  .none
std::sort(v.begin(), v.end());           -> cc::sort(v);                          // <clean-core/algorithm/sort.hh>, NOT stable
std::reverse(v.begin(), v.end());        -> cc::reverse(v);
std::vector<bool>                        -> cc::bitset                            // <clean-core/container/bitset.hh>
std::vector<T> that must never be copied -> cc::unique_vector<T>                  // move-only, else the same API
```

### Deliberately absent

- **Iterator positions** (`insert(it, …)`, `erase(it)`): every position is an index, and every range an index pair or `{.offset, .size}`.
- **`at()` and exceptions**: out-of-range access is a bug, caught by `CC_ASSERT` in builds that have it.
- **`resize(n)` with a guessed initialization**: each `resize_to_*` names what the new elements hold.
- **The erase-remove idiom**: `remove_all_where` is one call and returns how many went.

## Other sequence containers

```cpp
std::array<T, N>                         -> cc::fixed_array<T, N>                 // <clean-core/container/fixed_array.hh>
std::vector<T> of fixed size, on the heap -> cc::array<T>                         // no growth ops; cc::unique_array<T> move-only
std::inplace_vector<T, N>                -> cc::fixed_vector<T, N>                // pushing past N asserts, never spills
boost::small_vector / absl::InlinedVector -> cc::small_vector<T, N>               // N is a minimum inline capacity
std::deque<T>                            -> cc::ringbuffer<T>                     // push and pop at both ends; content can wrap, no data()
std::queue<T>  std::stack<T>             -> cc::ringbuffer<T>  cc::vector<T>      // no adaptors: push_back + pop_front / pop_back
fixed-size history window                -> cc::fixed_ringbuffer<T, N>  rb.push_back_overwriting(x);
std::list<T>  std::forward_list<T>       -> none: a cc::vector, with remove_at_unordered where order does not matter
std::vector<bool>  std::bitset<N>        -> cc::bitset  cc::fixed_bitset<N>        // no | & ^ ~: set_all_of / retain_all_of / unset_all_of
q.empty() on a bitset                    -> bs.none_set();                         // a bitset has no empty(), on purpose
```

## Views

```cpp
std::span<T>                             -> cc::span<T>                           // <clean-core/container/span.hh>
std::span<T, N>                          -> cc::fixed_span<T, N>
s.subspan(off, n);                       -> s.subspan({.offset = off, .size = n});  s.subspan({.start = a, .end = b});
s.first(n);  s.last(n);                  -> s.first_n(n);  s.last_n(n);           // assert in range; _clamped variants clamp
std::as_bytes(s);  std::as_writable_bytes(s); -> s.as_bytes();  s.as_mutable_bytes();  cc::as_bytes(c);
reinterpret_cast over a span             -> s.reinterpret_as<U>();  s.try_reinterpret_as<U>();
std::mdspan / a strided view             -> cc::strided_span<T>                   // a byte stride; ss.try_as_span()
std::shared_ptr<std::vector<T>> passed around as a view -> cc::pinned_data<T>     // a span with a shared owner
```

## Strings

```cpp
std::string                              -> cc::string                            // <clean-core/string/string.hh>; UTF-8, SSO
std::string_view                         -> cc::string_view                       // converts to cc::string implicitly, copying
std::string(n, c)                        -> cc::string::create_filled(n, c);
s.c_str();                               -> s.c_str_materialize();                // data() is NOT null-terminated
s.substr(pos, n);                        -> s.substring({.offset = pos, .size = n});  s.subview(...) for a view
s.find(x) == std::string::npos           -> s.find(x) == -1                       // positions are isize, -1 when absent
s.find(x) != npos  (C++23 contains)      -> s.contains(x);
s.starts_with(x);  s.ends_with(x);       -> same
s.append(x);  s += x;  s.push_back(c);   -> same
s.insert(pos, x);                        -> s.insert_at(i, c);  s.insert_range_at(i, sv);
s.replace(pos, n, x);                    -> s.replace({.offset = pos, .size = n}, x);
s.erase(pos, n);                         -> s.replace({.offset = pos, .size = n}, "");
replace every occurrence (no std one)    -> s.replace_all(from, to);  s.replace_first(from, to);  s.replace_last(from, to);
std::transform(..., ::tolower)           -> s.to_lower_ascii();  s.make_lower_ascii();   // ASCII only, on purpose
s.resize(n);                             -> s.resize_to_defaulted(n);  s.resize_to_filled(n, c);  s.resize_down_to(n);
s.reserve(n);                            -> s.reserve_back(n);                    // n MORE bytes
strlen(p);  strcmp(a, b);                -> cc::string_view(p).size();  cc::string_view(a) == cc::string_view(b);
std::to_string(v);                       -> cc::to_string(v);                     // <clean-core/string/to_string.hh>
std::to_chars(...);                      -> cc::to_chars(buf, v);
std::stoi(s);  std::from_chars(...);  strtod -> cc::from_string<int>(s);          // -> cc::optional; rejects "12abc", "+1", " 1"
std::format("{}", x);                    -> cc::format("{}", x);                  // <clean-core/string/format.hh>, checked at compile time
std::format_to(back_inserter(s), ...);   -> cc::format_append(s, "...", x);  s.appendf("...", x);
std::format_to_n(buf, n, ...);           -> cc::format_to(cc::span<char>(buf, n), "...", x);
std::formatter<T> specialization         -> cc::custom::formatter<T>, or a member to_string()
std::print / std::println / printf       -> cc::print(...);  cc::println(...);    // <clean-core/string/print.hh>
std::cout << x;  std::cerr << x;         -> cc::println("{}", x);  cc::eprintln("{}", x);
logging through std::cout in a library   -> CC_LOG_INFO / CC_LOG_WARNING           // a library never prints: docs/logging.md
std::regex                               -> none: cc::glob_matches(pattern, text, cc::glob_option::text) covers wildcards
```

## Optional, expected, variant, tuple

```cpp
std::optional<T>                         -> cc::optional<T>                       // <clean-core/error/optional.hh>
*o;  o->m;                               -> o.value();  o.value().m;              // no operator* / ->; value() asserts when empty
o.emplace(args...);                      -> o.emplace_value(args...);
o.transform(f);                          -> o.map(f);
o.reset();  std::nullopt                 -> o = cc::nullopt;
std::expected<T, E>                      -> cc::result<T, E>                      // E defaults to cc::any_error
std::unexpected(e)                       -> cc::error(e)
throw std::runtime_error("boom")         -> return cc::error("boom");             // a result, not an exception
propagate an error upward                -> CC_RETURN_IF_ERROR(expr);
std::variant<Ts...>                      -> cc::variant<Ts...>                    // alternatives must be distinct types
std::visit(f, v);                        -> v.visit(f...);                        // handlers combine into one overload set
std::holds_alternative<T>(v);            -> v.is<T>();
std::get<T>(v);  std::get_if<T>(&v);     -> v.as<T>();  v.try_as<T>();
std::tuple<Ts...>  std::make_tuple(...)  -> cc::tuple<Ts...>  cc::tuple{...}      // index-based only: get<I>, no get<T>
std::pair<A, B>                          -> cc::pair<A, B>
std::apply(f, t);                        -> cc::apply(f, t);
```

## Hash maps and sets

```cpp
std::unordered_map<K, V>                 -> cc::map<K, V>                         // <clean-core/container/map.hh>
std::unordered_set<T>                    -> cc::set<T>                            // <clean-core/container/set.hh>
std::map<K, V>  std::set<T>  (ordered)   -> cc::map, then sort the keys when the order is needed; or a sorted cc::vector
m.find(k) != m.end()                     -> m.contains(k);
auto it = m.find(k); it->second          -> m.get_ptr(k);                        // -> V* or nullptr
m.at(k);                                 -> m.get(k);                             // asserts present; nothing throws
m[k] = v;                                -> same                                  // no const operator[]
m.try_emplace(k, args...);               -> m.entry(k).get_or_emplace(args...);
m.insert_or_assign(k, v);                -> m[k] = v;
m.erase(k);                              -> same, -> bool removed
s.insert(x).second                       -> s.insert(x);                          // -> bool newly added
std::hash<T> specialization              -> friend u64 hash(T const&)            // docs/customization-points.md
boost::hash_combine                      -> cc::combine_hash(a, b);  cc::make_hash(a, b, ...);
```

## Algorithms

Scanning is `cc::sequence`'s job, reached through a container's `values()`; ordering is `<clean-core/algorithm/sort.hh>`.

```cpp
std::sort(first, last);                  -> cc::sort(range);                      // NOT stable
std::sort(..., comp);                    -> cc::sort(range, comp);  cc::sort_by(range, key);
std::stable_sort(...);                   -> cc::sort_stable(range);  cc::sort_stable_by(range, key);
std::partial_sort(...);                  -> cc::sort_first(range, count);
std::nth_element(...);                   -> cc::sort_at(range, i);
std::partition(...);                     -> cc::partition_by(range, is_right);    // -> isize split point
std::lower_bound / std::upper_bound      -> cc::first_at_least_in_sorted / cc::first_greater_in_sorted
std::binary_search                       -> cc::find_in_sorted
std::reverse(...);                       -> cc::reverse(range);
std::shuffle(...);                       -> rng.shuffle(range);                   // rng is a cc::random
std::find_if / std::any_of / std::all_of -> c.values().find(p);  .any(p);  .all(p);  .none(p);
std::count_if(...);                      -> c.values().count_if(p);
std::accumulate(...);                    -> c.values().sum_from(0);
std::min_element / std::max_element      -> c.values().index_of_min();  .min_ptr();  .min_max();
std::equal / std::lexicographical_compare -> c.values().equals(r);  .compare(r);
std::views::filter / transform / reverse -> c.values().filter(p);  .map(f);  .reversed();
std::ranges::to<std::vector>(...)        -> .to_vector();
std::views::iota(a, b)                   -> cc::iota(a, b);
std::min / std::max / std::clamp         -> cc::min(a, b);  cc::max(a, b);  cc::clamp(v, lo, hi);
std::move / std::forward / std::swap / std::exchange -> cc::move(v);  cc::forward<T>(v);  cc::swap(a, b);  cc::exchange(o, n);
std::invoke(f, args...);                 -> cc::invoke(f, args...);
std::memcpy / std::memset / std::memcmp  -> cc::memcpy(d, s, n);  cc::memset(d, v, n);  cc::memcmp(a, b, n);
std::popcount / std::bit_ceil / std::countl_zero -> cc::popcount(x);  cc::bit_ceil(x);  cc::count_leading_zeroes(x);
std::isnan / std::isfinite               -> cc::is_nan(x);  cc::is_finite(x);
std::mt19937 + std::uniform_int_distribution -> cc::random rng(seed);  rng.uniform(a, b);
```

## Callables and memory

```cpp
std::function<R(Args...)>                -> cc::unique_function<R(Args...)>       // owning, move-only
std::function as a parameter, not stored -> cc::function_ref<R(Args...)>         // non-owning, must outlive the call
std::unique_ptr<T>  std::make_unique<T>  -> cc::unique_ptr<T>  cc::make_unique<T>(args...)
p.reset();                               -> p = nullptr;
std::shared_ptr<T>  std::make_shared<T>  -> cc::shared_ptr<T>  cc::make_shared<T>(args...)   // provisional: no aliasing ctor
std::weak_ptr<T>                         -> cc::weak_ptr<T>
std::pmr::memory_resource                -> cc::memory_resource                   // cc::default_memory_resource is mimalloc
a scope guard                            -> CC_DEFER { cleanup(); };              // captures by reference
```

## Threads, atomics and time

```cpp
std::thread                              -> cc::async, or a cc::threaded_actor;  cc::native_thread::start(f) as the escape hatch
t.detach();                              -> none: a cc::native_thread must be joined
std::this_thread::sleep_for(d);          -> cc::this_thread_sleep_secs(secs);
std::this_thread::yield();               -> cc::this_thread_yield();
std::thread::hardware_concurrency()      -> cc::recommended_worker_count();      // respects affinity and cgroup quota
std::this_thread::get_id()               -> cc::current_thread_id();
std::atomic<T>  std::atomic_ref<T>       -> cc::atomic<T>  cc::atomic_ref<T>      // <clean-core/thread/atomic.hh>; never name std::atomic
std::memory_order_acquire                -> cc::memory_order_acquire
std::mutex + the data it guards          -> cc::mutex<T>  m.lock([](T& d) { ... });   // the data is only reachable under the lock
std::lock_guard / std::unique_lock       -> m.lock(f);  auto g = m.lock_scoped();
std::chrono::steady_clock::now()         -> cc::current_time_steady_secs();       // -> double seconds; no duration types
std::chrono::system_clock::now()         -> cc::current_time_wall_secs();
std::localtime / std::chrono::zoned_time -> cc::local_calendar_time(wall_secs);
__rdtsc()                                -> cc::current_cycles();
```

## Deliberately absent, everywhere

- **Exceptions for control flow**: a fallible call returns `cc::result`, and a broken precondition is a `CC_ASSERT`.
- **`size_t` sizes**: every size and index is `isize`, so `-1` is a valid "not found" and a loop counting down cannot wrap.
- **Iterator pairs**: algorithms take a whole range, and positions are indices.
- **`<chrono>` types**: time is a `double` of seconds, steady or wall, and the function name says which.
- **`<iostream>`**: `cc::print` for a tool's output, `CC_LOG_*` for a library's diagnostics.
