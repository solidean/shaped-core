#pragma once

#include <clean-core/common/assert.hh>
#include <clean-core/common/hash.hh> // cc::make_hash_range
#include <clean-core/common/utility.hh>
#include <clean-core/container/impl/allocating_container.hh>
#include <clean-core/error/optional.hh>
#include <clean-core/fwd.hh>

#include <initializer_list>
#include <new>
#include <type_traits>

/// Growable vector with small-vector optimization: the first elements live inline, and the buffer spills to the heap only once the size exceeds the inline capacity.
/// Reach for it where the common case holds a handful of elements but an occasional overflow must still work.
///
/// `N` is a *minimum* inline capacity, not the exact one.
/// The buffer auto-grows to fill the storage footprint, so `inline_capacity()` is >= N — `small_vector<int, 4>` holds 9 inline.
///
/// Storage is a single raw buffer: elements at the front, then a `u32` size, and the tagged memory-resource pointer as the trailing 8 bytes.
/// The pointer's low bit marks inline mode, which an 8-aligned pointer leaves free.
/// In heap mode a `data_heap` is placement-constructed so its resource word overlaps that trailing tag word, making the mode readable either way.
///
/// The struct is **48 B** where pointers are 64-bit and `alignof(T) <= 8`, and grows only to fit a larger inline buffer.
/// Over-aligned `T` needs no special handling: the struct picks up `alignof(T)`, and the footprint rounds up to it.
/// So `small_vector<float4, 2>` (16 B, 16-aligned) is still 48 B, while `small_vector<float8, 1>` (32 B, 32-aligned) rounds to 64 B.
///
/// The heap side is a `cc::allocating_container<T>`, so growth strategy, cache-line alignment, memory resources and exception guarantees are `cc::vector`'s.
/// The public surface mirrors `cc::vector` too — create_* factories, the resize_* family, pop_back/remove_back, extract_allocation.
/// `is_inline()` reports whether storage is still the inline buffer; a reference taken while it is true does not survive the spill to the heap.
/// Value semantics (deep copy); a moved-from small_vector is left empty and inline.
///
/// See [containers](../../../docs/containers.md) for the contracts every container shares.
///
/// Usage:
///   cc::small_vector<int, 4> v; // holds >= 4 ints without allocating (9 in practice)
///   v.push_back(1);
///   v.emplace_back(2);
///   for (int x : v) { ... }
template <class T, cc::isize N>
struct cc::small_vector
{
    static_assert(std::is_object_v<T> && !std::is_const_v<T>, "small_vector needs non-const object elements");
    static_assert(N >= 1, "inline capacity N must be >= 1");

    // factories (mirroring cc::vector)
public:
    /// Empty, but with a specific memory resource used once it spills to the heap.
    [[nodiscard]] static small_vector create_with_resource(cc::memory_resource const* resource)
    {
        small_vector v;
        v.initialize_small_empty(resource);
        return v;
    }

    /// Adopts an existing allocation — always heap mode, even if its content would fit inline (mirrors
    /// cc::vector / cc::string). Its live objects become the elements; its resource becomes sticky.
    [[nodiscard]] static small_vector create_from_allocation(cc::allocation<T> data)
    {
        small_vector v;
        v._destroy();
        // placement-new writes the (untagged) adopted resource onto the tag word => heap mode
        ::new (static_cast<void*>(v._storage + k_heap_off)) data_heap(data_heap::create_from_allocation(cc::move(data)));
        return v;
    }

    /// `size` default-constructed (value-initialized) elements.
    [[nodiscard]] static small_vector create_defaulted(isize size, cc::memory_resource const* resource = nullptr)
    {
        small_vector v = create_with_resource(resource);
        v.resize_to_defaulted(size);
        return v;
    }

    /// `size` elements, each a copy of `value`.
    [[nodiscard]] static small_vector create_filled(isize size,
                                                    T const& value,
                                                    cc::memory_resource const* resource = nullptr)
    {
        small_vector v = create_with_resource(resource);
        v.resize_to_filled(size, value);
        return v;
    }

    /// `size` uninitialized elements (trivial types only) — the caller must fill them before reading.
    [[nodiscard]] static small_vector create_uninitialized(isize size, cc::memory_resource const* resource = nullptr)
    {
        small_vector v = create_with_resource(resource);
        v.resize_to_uninitialized(size);
        return v;
    }

    /// A deep copy of `source`.
    [[nodiscard]] static small_vector create_copy_of(cc::span<T const> source,
                                                     cc::memory_resource const* resource = nullptr)
    {
        small_vector v = create_with_resource(resource);
        v.reserve(source.size());
        for (auto const& e : source)
            v.push_back(e);
        return v;
    }

    /// Empty, with capacity reserved for at least `capacity` elements without reallocation.
    [[nodiscard]] static small_vector create_with_capacity(isize capacity, cc::memory_resource const* resource = nullptr)
    {
        small_vector v = create_with_resource(resource);
        v.reserve(capacity);
        return v;
    }

    // ctors / dtor / assignment
public:
    small_vector() { initialize_small_empty(nullptr); }

    small_vector(std::initializer_list<T> init)
    {
        initialize_small_empty(nullptr);
        reserve(isize(init.size()));
        for (auto const& e : init)
            push_back(e);
    }

    small_vector(small_vector const& rhs) { _init_copy(rhs); }
    small_vector(small_vector&& rhs) noexcept { _init_move(cc::move(rhs)); }

    small_vector& operator=(small_vector const& rhs)
    {
        if (this != &rhs)
        {
            _destroy();
            _init_copy(rhs);
        }
        return *this;
    }

    small_vector& operator=(small_vector&& rhs) noexcept
    {
        if (this != &rhs)
        {
            _destroy();
            _init_move(cc::move(rhs));
        }
        return *this;
    }

    ~small_vector() { _destroy(); }

    // element access
public:
    [[nodiscard]] T& operator[](isize i)
    {
        CC_ASSERT(i >= 0 && i < size(), "small_vector index out of bounds");
        return data()[i];
    }
    [[nodiscard]] T const& operator[](isize i) const
    {
        CC_ASSERT(i >= 0 && i < size(), "small_vector index out of bounds");
        return data()[i];
    }

    [[nodiscard]] T& front()
    {
        CC_ASSERT(!empty(), "front() on empty small_vector");
        return data()[0];
    }
    [[nodiscard]] T const& front() const
    {
        CC_ASSERT(!empty(), "front() on empty small_vector");
        return data()[0];
    }
    [[nodiscard]] T& back()
    {
        CC_ASSERT(!empty(), "back() on empty small_vector");
        return data()[size() - 1];
    }
    [[nodiscard]] T const& back() const
    {
        CC_ASSERT(!empty(), "back() on empty small_vector");
        return data()[size() - 1];
    }

    [[nodiscard]] T* data() { return is_small() ? sso_ptr() : heap_ptr()->data(); }
    [[nodiscard]] T const* data() const { return is_small() ? sso_ptr() : heap_ptr()->data(); }

    // iterators
public:
    [[nodiscard]] T* begin() { return data(); }
    [[nodiscard]] T* end() { return data() + size(); }
    [[nodiscard]] T const* begin() const { return data(); }
    [[nodiscard]] T const* end() const { return data() + size(); }

    // sequences
public:
    /// The elements as a cc::sequence, referencing this vector, or owning it when called on a temporary.
    [[nodiscard]] constexpr auto values(this auto&& self)
    {
        return cc::impl::seq_contiguous_values<false>(cc::forward<decltype(self)>(self));
    }
    /// Whether some element equals v, by a linear scan; the same as values().contains(v).
    template <class V>
    [[nodiscard]] constexpr bool contains(V const& v) const
    {
        return values().contains(v);
    }

    /// The index sequence 0 .. size(), whose contains(i) is a bounds check.
    [[nodiscard]] constexpr auto indices() const { return cc::impl::seq_index_values<false>(*this); }

    // queries
public:
    [[nodiscard]] isize size() const { return is_small() ? isize(sso_size()) : heap_ptr()->size(); }
    [[nodiscard]] bool empty() const { return size() == 0; }
    [[nodiscard]] isize size_bytes() const { return size() * isize(sizeof(T)); }
    [[nodiscard]] isize capacity() const
    {
        return is_small() ? k_inline_cap : heap_ptr()->size() + heap_ptr()->capacity_back();
    }
    [[nodiscard]] isize capacity_back() const { return capacity() - size(); }
    [[nodiscard]] bool has_capacity_back_for(isize count) const { return capacity_back() >= count; }

    /// Compile-time inline capacity (elements storable without any allocation). `N` is a minimum: the
    /// inline buffer auto-grows to fill the storage footprint, so this is >= N (e.g. 9 for <int, 4>).
    [[nodiscard]] static constexpr isize inline_capacity() { return k_inline_cap; }

    /// Whether the current storage is the inline buffer (i.e. no heap allocation is held).
    [[nodiscard]] bool is_inline() const { return is_small(); }

    // appending / removing
public:
    void push_back(T const& value) { emplace_back(value); }
    void push_back(T&& value) { emplace_back(cc::move(value)); }

    template <class... Args>
    T& emplace_back(Args&&... args)
    {
        if (is_small())
        {
            if (isize(sso_size()) < k_inline_cap)
            {
                T* const slot = sso_ptr() + sso_size();
                new (cc::placement_new, slot) T(cc::forward<Args>(args)...);
                ++sso_size();
                return *slot;
            }
            _spill_to_heap(isize(sso_size()) + 1);
        }
        return heap_ptr()->emplace_back(cc::forward<Args>(args)...);
    }

    /// Appends every element of `range` to the back.
    /// A sized range that will not fit inline spills once, sized for the finished vector, rather than growing element by element.
    template <class Range>
    void push_back_range(Range const& range)
    {
        if constexpr (requires { isize(range.size()); })
        {
            auto const count = isize(range.size());
            if (is_small() && isize(sso_size()) + count > k_inline_cap)
                _spill_to_heap(isize(sso_size()) + count);
        }

        if (!is_small())
        {
            heap_ptr()->push_back_range(range);
            return;
        }

        for (auto&& e : range)
            emplace_back(cc::forward<decltype(e)>(e));
    }

    /// Removes and returns the last element.
    /// Precondition: !empty().
    [[nodiscard("use remove_back() if you don't need the return value")]] T pop_back()
    {
        CC_ASSERT(!empty(), "pop_back() on empty small_vector");
        T value = cc::move(back());
        remove_back();
        return value;
    }

    /// Removes the last element without returning it.
    /// Precondition: !empty().
    void remove_back()
    {
        CC_ASSERT(!empty(), "remove_back() on empty small_vector");
        if (is_small())
        {
            --sso_size();
            sso_ptr()[sso_size()].~T();
        }
        else
            heap_ptr()->remove_back();
    }

    /// Constructs an element at the back without reallocation — the existing capacity must suffice.
    template <class... Args>
    T& emplace_back_stable(Args&&... args)
    {
        CC_ASSERT(has_capacity_back_for(1), "emplace_back_stable requires spare capacity (would reallocate)");
        if (is_small())
        {
            T* const slot = sso_ptr() + sso_size();
            new (cc::placement_new, slot) T(cc::forward<Args>(args)...);
            ++sso_size();
            return *slot;
        }
        return heap_ptr()->emplace_back_stable(cc::forward<Args>(args)...);
    }
    T& push_back_stable(T const& value) { return emplace_back_stable(value); }
    T& push_back_stable(T&& value) { return emplace_back_stable(cc::move(value)); }

    // insertion at a position
public:
    /// Constructs an element at `idx` from `args...`, shifting everything at or after `idx` up by one, and returns a reference to it.
    /// The element is built into a temporary first, so `v.emplace_at(i, v[0])` stays safe across a spill to the heap.
    /// `idx == size()` is the append position and is legal.
    /// Precondition: 0 <= idx <= size().
    /// O(size() - idx).
    template <class... Args>
    T& emplace_at(isize idx, Args&&... args)
    {
        CC_ASSERT(idx >= 0 && idx <= size(), "emplace_at index out of bounds");

        // Built before any spill, so args may reference our own elements.
        auto value = T(cc::forward<Args>(args)...);

        if (is_small())
        {
            if (isize(sso_size()) < k_inline_cap)
            {
                isize const old_size = isize(sso_size());
                T* const d = sso_ptr();
                cc::impl::resize_object_window(d + idx, 0, 1, old_size - idx);

                // While the hole is open the tail is parked above it, alive but outside the size, so a throw truncates instead of leaking.
                auto guard = gap_guard{.start = d + idx + 1, .end = d + old_size + 1};
                sso_size() = u32(idx);
                T* const p = new (cc::placement_new, d + idx) T(cc::move(value));
                guard.dismiss();
                sso_size() = u32(old_size + 1);

                return *p;
            }
            _spill_to_heap(isize(sso_size()) + 1);
        }
        return heap_ptr()->emplace_at(idx, cc::move(value));
    }

    /// Inserts a copy of `value` at `idx`.
    /// See emplace_at for guarantees and complexity.
    T& insert_at(isize idx, T const& value) { return emplace_at(idx, value); }

    /// Inserts `value` at `idx` by move.
    /// See emplace_at for guarantees and complexity.
    T& insert_at(isize idx, T&& value) { return emplace_at(idx, cc::move(value)); }

    /// Inserts the elements of `range` at `idx`, and returns the span of the newly inserted elements.
    ///
    ///   [head][tail]  ->  [head][range][tail]        with `idx` elements in the head
    ///
    /// `range` must be sized, and must not alias this vector's own elements.
    /// Precondition: 0 <= idx <= size().
    template <class Range>
    cc::span<T> insert_range_at(isize idx, Range const& range)
    {
        CC_ASSERT(idx >= 0 && idx <= size(), "insert_range_at index out of bounds");
        return replace_range({.offset = idx, .size = 0}, range);
    }

    /// Swaps the run of elements `r` out for the elements of `range`, and returns the span the range now occupies.
    ///
    ///   [head][r.size elements at r.offset][tail]  ->  [head][range][tail]
    ///
    /// `r.size` and `range.size()` are independent, so the vector grows or shrinks by the difference and either may be zero.
    /// The tail behind the replaced run moves exactly once, whichever way that goes.
    /// `range` must be SIZED, and must not alias this vector's own elements.
    /// A replacement that shrinks the vector never leaves the inline buffer, and one that outgrows it spills exactly once.
    /// Precondition: 0 <= r.offset && 0 <= r.size && r.offset + r.size <= size().
    template <class Range>
    cc::span<T> replace_range(cc::offset_size r, Range const& range)
    {
        static_assert(
            requires(Range const& r2) { isize(r2.size()); },
            "replace_range / insert_range_at need a SIZED range (one exposing .size()): the gap has to be "
            "opened before any element can be read. Materialize the range into a cc::vector first.");
        CC_ASSERT(r.offset >= 0 && r.size >= 0 && r.offset + r.size <= size(), "replace_range out of bounds");

        isize const start = r.offset;
        isize const count = r.size;
        isize const new_count = isize(range.size());
        isize const final_size = size() - count + new_count;

        // Spill on the RESULT size rather than the current one, so a shrinking replace on a full inline buffer stays
        // inline and a growing one allocates exactly once, already sized for the finished vector.
        if (is_small() && final_size > k_inline_cap)
            _spill_to_heap(final_size);

        if (!is_small())
            return heap_ptr()->replace_range(r, range);

        isize const old_size = isize(sso_size());
        T* const d = sso_ptr();

        if constexpr (requires(Range const& r) {
                          r.data();
                          requires std::is_same_v<std::remove_cv_t<std::remove_pointer_t<decltype(r.data())>>, T>;
                      })
        {
            auto const* const p_src = range.data();
            CC_ASSERT(new_count == 0 || p_src + new_count <= d || p_src >= d + old_size,
                      "replace_range source must not alias the vector's own elements — copy it first");
        }

        isize const tail_count = old_size - start - count;
        cc::impl::resize_object_window(d + start, count, new_count, tail_count);

        auto guard = gap_guard{.start = d + start + new_count, .end = d + start + new_count + tail_count};
        sso_size() = u32(start);
        for (auto&& e : range)
        {
            new (cc::placement_new, d + isize(sso_size())) T(cc::forward<decltype(e)>(e));
            ++sso_size();
        }
        CC_ASSERT(isize(sso_size()) == start + new_count, "range.size() disagreed with the elements the range yielded");
        guard.dismiss();
        sso_size() = u32(final_size);

        return cc::span<T>(d + start, new_count);
    }

    /// Removes and returns the element at `idx`, preserving order.
    /// Precondition: 0 <= idx < size().
    [[nodiscard]] T pop_at(isize idx)
    {
        T value = cc::move((*this)[idx]);
        remove_at(idx);
        return value;
    }
    /// Removes the element at `idx`, preserving order (O(n) compaction).
    /// Precondition: 0 <= idx < size().
    void remove_at(isize idx)
    {
        CC_ASSERT(idx >= 0 && idx < size(), "remove_at index out of bounds");
        T* const d = data();
        cc::impl::compact_move_objects_backward(d + idx, d + idx + 1, d + size());
        _shrink_to(size() - 1);
    }
    /// Removes and returns the element at `idx` by swapping in the last element (O(1), does not preserve order).
    [[nodiscard]] T pop_at_unordered(isize idx)
    {
        T value = cc::move((*this)[idx]);
        remove_at_unordered(idx);
        return value;
    }
    /// Removes the element at `idx` by swapping in the last element (O(1), does not preserve order).
    void remove_at_unordered(isize idx)
    {
        CC_ASSERT(idx >= 0 && idx < size(), "remove_at_unordered index out of bounds");
        isize const last = size() - 1;
        if (idx != last)
            data()[idx] = cc::move(data()[last]);
        _shrink_to(last);
    }

    /// Removes the `r.size` elements at `r.offset`, preserving order.
    /// Precondition: r.offset + r.size <= size().
    void remove_at_range(cc::offset_size r)
    {
        CC_ASSERT(r.offset >= 0 && r.size >= 0 && r.offset + r.size <= size(), "remove_at_range out of bounds");
        if (r.size == 0)
            return;
        T* const d = data();
        cc::impl::compact_move_objects_backward(d + r.offset, d + r.offset + r.size, d + size());
        _shrink_to(size() - r.size);
    }
    /// Removes the `r.size` elements at `r.offset` by moving trailing elements into the gap (unordered).
    void remove_at_range_unordered(cc::offset_size r)
    {
        CC_ASSERT(r.offset >= 0 && r.size >= 0 && r.offset + r.size <= size(), "remove_at_range_unordered out of "
                                                                               "bounds");
        if (r.size == 0)
            return;
        T* const d = data();
        cc::impl::compact_move_objects_backward(d + r.offset, d + size() - r.size, d + size());
        _shrink_to(size() - r.size);
    }
    /// Removes the range [start, end), preserving order.
    /// Precondition: start <= end <= size().
    void remove_from_to(isize start, isize end)
    {
        CC_ASSERT(start >= 0 && start <= end && end <= size(), "remove_from_to out of bounds");
        remove_at_range({.offset = start, .size = end - start});
    }
    /// Removes the range [start, end) by moving trailing elements into the gap (unordered).
    void remove_from_to_unordered(isize start, isize end)
    {
        CC_ASSERT(start >= 0 && start <= end && end <= size(), "remove_from_to_unordered out of bounds");
        remove_at_range_unordered({.offset = start, .size = end - start});
    }

    /// Removes every element for which `pred` is true (preserving order); returns the number removed.
    template <class Pred>
    isize remove_all_where(Pred&& pred)
    {
        T* const d = data();
        isize const n = size();
        isize write = 0;
        for (isize read = 0; read < n; ++read)
            if (!pred(d[read]))
            {
                if (write != read)
                    d[write] = cc::move(d[read]);
                ++write;
            }
        _shrink_to(write);
        return n - write;
    }
    /// Removes the first element matching `pred`; returns its index, or nullopt if none matched.
    template <class Pred>
    cc::optional<isize> remove_first_where(Pred&& pred)
    {
        for (isize i = 0, n = size(); i < n; ++i)
            if (pred((*this)[i]))
            {
                remove_at(i);
                return i;
            }
        return {};
    }
    /// Removes the last element matching `pred`; returns its index, or nullopt if none matched.
    template <class Pred>
    cc::optional<isize> remove_last_where(Pred&& pred)
    {
        for (isize i = size() - 1; i >= 0; --i)
            if (pred((*this)[i]))
            {
                remove_at(i);
                return i;
            }
        return {};
    }
    /// Removes every element equal to `value`; returns the number removed.
    isize remove_all_value(T const& value)
    {
        return remove_all_where([&](T const& e) { return e == value; });
    }
    /// Removes the first element equal to `value`; returns its index, or nullopt.
    cc::optional<isize> remove_first_value(T const& value)
    {
        return remove_first_where([&](T const& e) { return e == value; });
    }
    /// Removes the last element equal to `value`; returns its index, or nullopt.
    cc::optional<isize> remove_last_value(T const& value)
    {
        return remove_last_where([&](T const& e) { return e == value; });
    }
    /// Keeps only the elements for which `pred` is true (preserving order); returns the number removed.
    template <class Pred>
    isize retain_all_where(Pred&& pred)
    {
        return remove_all_where([&](T const& e) { return !pred(e); });
    }

    /// Destroys all elements; size becomes 0. Keeps the current storage mode and capacity.
    void clear()
    {
        if (is_small())
        {
            cc::impl::destroy_objects_in_reverse(sso_ptr(), sso_ptr() + isize(sso_size()));
            sso_size() = 0;
        }
        else
            heap_ptr()->clear();
    }

    /// Assigns `value` to every existing element.
    void fill(T const& value)
    {
        for (isize i = 0, n = size(); i < n; ++i)
            data()[i] = value;
    }

    // capacity / sizing (mirroring cc::vector)
public:
    /// Ensures storage for at least `count` elements without further reallocation (exponential growth).
    void reserve(isize count)
    {
        if (capacity() >= count)
            return;
        if (is_small())
            _spill_to_heap(count);
        else
            heap_ptr()->reserve_back(count - heap_ptr()->size());
    }

    /// Ensures storage for at least `count` elements, allocating exactly (no exponential slack).
    void reserve_exact(isize count)
    {
        if (capacity() >= count)
            return;
        if (is_small())
            _spill_to_heap(count, /*exact*/ true);
        else
            heap_ptr()->reserve_back_exact(count - heap_ptr()->size());
    }

    /// Shrinks to `new_size` by destroying trailing elements.
    /// Precondition: new_size <= size().
    void resize_down_to(isize new_size)
    {
        CC_ASSERT(new_size >= 0 && new_size <= size(), "resize_down_to: new_size must be in [0, size()]");
        _shrink_to(new_size);
    }

    /// Resizes to `new_size`; new elements are value-initialized.
    void resize_to_defaulted(isize new_size)
    {
        CC_ASSERT(new_size >= 0, "small_vector size must be >= 0");
        if (new_size <= size())
            return _shrink_to(new_size);
        reserve(new_size);
        if (is_small())
        {
            T* p = sso_ptr() + sso_size();
            cc::impl::default_create_objects_to(p, new_size - isize(sso_size()));
            sso_size() = u32(new_size);
        }
        else
            heap_ptr()->resize_to_defaulted(new_size);
    }

    /// Resizes to `new_size`; new elements are copies of `value`.
    void resize_to_filled(isize new_size, T const& value)
    {
        CC_ASSERT(new_size >= 0, "small_vector size must be >= 0");
        if (new_size <= size())
            return _shrink_to(new_size);
        reserve(new_size);
        if (is_small())
        {
            T* p = sso_ptr() + sso_size();
            cc::impl::fill_create_objects_to(p, new_size - isize(sso_size()), value);
            sso_size() = u32(new_size);
        }
        else
            heap_ptr()->resize_to_filled(new_size, value);
    }

    /// Resizes to `new_size`; new elements are left uninitialized (trivial types only).
    void resize_to_uninitialized(isize new_size)
    {
        static_assert(std::is_trivially_copyable_v<T>, "resize_to_uninitialized requires a trivially copyable T");
        CC_ASSERT(new_size >= 0, "small_vector size must be >= 0");
        if (new_size <= size())
            return _shrink_to(new_size);
        reserve(new_size);
        if (is_small())
            sso_size() = u32(new_size); // new elements intentionally uninitialized
        else
            heap_ptr()->resize_to_uninitialized(new_size);
    }

    /// Resizes to `new_size`; new elements are constructed with `args...`.
    template <class... Args>
    void resize_to_constructed(isize new_size, Args&&... args)
    {
        CC_ASSERT(new_size >= 0, "small_vector size must be >= 0");
        if (new_size <= size())
            return _shrink_to(new_size);
        reserve(new_size);
        while (size() < new_size)
            emplace_back_stable(args...); // args reused (copied) for each new element
    }

    /// Clears, then resizes to `new_size` with value-initialized elements.
    void clear_resize_to_defaulted(isize new_size)
    {
        clear();
        resize_to_defaulted(new_size);
    }
    /// Clears, then resizes to `new_size` with copies of `value`.
    void clear_resize_to_filled(isize new_size, T const& value)
    {
        clear();
        resize_to_filled(new_size, value);
    }
    /// Clears, then resizes to `new_size` with uninitialized elements (trivial types only).
    void clear_resize_to_uninitialized(isize new_size)
    {
        clear();
        resize_to_uninitialized(new_size);
    }
    /// Clears, then resizes to `new_size` with elements constructed from `args...`.
    template <class... Args>
    void clear_resize_to_constructed(isize new_size, Args&&... args)
    {
        clear();
        resize_to_constructed(new_size, cc::forward<Args>(args)...);
    }

    /// Ensures capacity for `count` more elements beyond the current size (exponential growth).
    void reserve_back(isize count) { reserve(size() + count); }
    /// Ensures capacity for `count` more elements beyond the current size (exact allocation).
    void reserve_back_exact(isize count) { reserve_exact(size() + count); }

    /// Reduces capacity toward the current size.
    /// If the elements fit inline this returns to inline storage and frees the heap allocation; otherwise it shrinks the heap allocation.
    void shrink_to_fit()
    {
        if (is_small())
            return; // inline storage is already minimal
        if (size() <= k_inline_cap)
        {
            // Re-inline: extract the allocation, move its elements into the inline buffer, then let the
            // extracted allocation destroy the moved-from originals and free its storage.
            cc::allocation<T> alloc = heap_ptr()->extract_allocation();
            heap_ptr()->~data_heap();
            initialize_small_empty(alloc.custom_resource); // keep the sticky resource
            T* dst = sso_ptr();
            cc::impl::move_create_objects_to(dst, alloc.obj_start, alloc.obj_end);
            sso_size() = u32(alloc.obj_end - alloc.obj_start);
        }
        else
            heap_ptr()->shrink_to_fit();
    }

    // allocation extraction
public:
    /// Extracts the underlying allocation, leaving this empty.
    /// If currently inline, the elements are first materialized into a fresh heap allocation.
    [[nodiscard]] cc::allocation<T> extract_allocation()
    {
        if (is_small())
            _spill_to_heap(isize(sso_size()), /*exact*/ true);
        cc::allocation<T> out = heap_ptr()->extract_allocation();
        heap_ptr()->~data_heap();
        initialize_small_empty(out.custom_resource); // keep the sticky resource
        return out;
    }

    /// Extracts the underlying allocation only if one is currently held (heap mode); returns nullopt while
    /// inline (nothing is allocated to hand out). Leaves this empty on success.
    [[nodiscard]] cc::optional<cc::allocation<T>> try_extract_allocation()
    {
        if (is_small())
            return {};
        cc::allocation<T> out = heap_ptr()->extract_allocation();
        heap_ptr()->~data_heap();
        initialize_small_empty(out.custom_resource); // keep the sticky resource
        return out;
    }

    /// Structural, order-dependent hash over the elements (independent of capacity / storage mode).
    [[nodiscard]] friend u64 hash(small_vector const& v) { return cc::make_hash_range(v); }

private:
    // Heap representation: a back-growing allocating_container over T (vector-like policy).
    struct data_heap : cc::allocating_container<T, data_heap>
    {
        static constexpr bool uses_capacity_front = false;
    };

    // Single raw-storage layout (S = k_struct_bytes bytes), regions laid out as:
    //   [0, S-12)  inline elements (offset 0 in both modes)
    //   [S-12, S-8) u32 size       (inline mode only)
    //   [S-8, S)    tagged resource pointer (the mode/tag word; last 8 bytes)
    // In heap mode a data_heap is placement-new'd at offset k_heap_off (= S-48) so its custom_resource
    // (at +k_res_off) lands exactly on the tag word and aliases it — the mode is readable either way.
    static constexpr isize k_alloc_bytes = isize(sizeof(cc::allocation<T>));                // 48
    static constexpr isize k_res_off = isize(offsetof(cc::allocation<T>, custom_resource)); // 40
    static constexpr isize k_res_word_bytes = k_alloc_bytes - k_res_off;                    // 8
    static constexpr isize k_trailer_bytes = k_res_word_bytes + isize(sizeof(u32));         // 12 (size + resource)
    static constexpr isize k_align = cc::max(alignof(cc::allocation<T>), alignof(T));       // >= 8
    static constexpr isize k_struct_bytes
        = cc::max(k_alloc_bytes, cc::align_up(N* isize(sizeof(T)) + k_trailer_bytes, k_align));

    // Actual inline capacity — N is a minimum; the buffer fills the free space before the trailer.
    static constexpr isize k_inline_cap = (k_struct_bytes - k_trailer_bytes) / isize(sizeof(T));

    static constexpr isize k_size_off = k_struct_bytes - k_trailer_bytes;      // u32 size; elements end here
    static constexpr isize k_res_word_off = k_struct_bytes - k_res_word_bytes; // tagged resource pointer (last 8 B)
    static constexpr isize k_heap_off = k_struct_bytes - k_alloc_bytes;        // data_heap placement in heap mode

    static_assert(sizeof(data_heap) == sizeof(cc::allocation<T>), "heap representation must equal the allocation");
    static_assert(k_inline_cap >= N, "inline capacity must be at least the requested minimum N");
    static_assert(k_heap_off + k_res_off == k_res_word_off, "heap resource word must alias the inline tag word");
    static_assert(k_struct_bytes % k_align == 0, "struct size must be a multiple of its alignment");
    static_assert(k_heap_off % isize(alignof(cc::allocation<T>)) == 0, "heap allocation must be suitably aligned");

    alignas(k_align) cc::byte _storage[k_struct_bytes];

    // Inline-buffer accessors (elements always at offset 0; size in the trailer).
    [[nodiscard]] T* sso_ptr() { return reinterpret_cast<T*>(_storage); }
    [[nodiscard]] T const* sso_ptr() const { return reinterpret_cast<T const*>(_storage); }
    [[nodiscard]] u32& sso_size() { return *reinterpret_cast<u32*>(_storage + k_size_off); }
    [[nodiscard]] u32 sso_size() const { return *reinterpret_cast<u32 const*>(_storage + k_size_off); }

    // Heap-representation object, live only in heap mode (placement-new'd at k_heap_off).
    [[nodiscard]] data_heap* heap_ptr() { return std::launder(reinterpret_cast<data_heap*>(_storage + k_heap_off)); }
    [[nodiscard]] data_heap const* heap_ptr() const
    {
        return std::launder(reinterpret_cast<data_heap const*>(_storage + k_heap_off));
    }

    // The tag word: a memory_resource pointer aliased by both modes (its low bit is the small-mode flag).
    [[nodiscard]] cc::memory_resource const*& tag_word()
    {
        return *reinterpret_cast<cc::memory_resource const**>(_storage + k_res_word_off);
    }
    [[nodiscard]] cc::memory_resource const* tag_word() const
    {
        return *reinterpret_cast<cc::memory_resource const* const*>(_storage + k_res_word_off);
    }

    // SSO tag: the low bit of the resource pointer marks inline mode, and an 8-aligned resource pointer leaves that bit free.
    // Read it mode-agnostically through the tag word, which aliases the heap allocation's resource.
    [[nodiscard]] bool is_small() const { return (reinterpret_cast<uintptr_t>(tag_word()) & 1) != 0; }
    [[nodiscard]] cc::memory_resource const* resource() const { return remove_small_tag(tag_word()); }

    [[nodiscard]] static cc::memory_resource const* add_small_tag(cc::memory_resource const* r)
    {
        return reinterpret_cast<cc::memory_resource const*>(reinterpret_cast<uintptr_t>(r) | 1);
    }
    [[nodiscard]] static cc::memory_resource const* remove_small_tag(cc::memory_resource const* r)
    {
        return reinterpret_cast<cc::memory_resource const*>(reinterpret_cast<uintptr_t>(r) & ~uintptr_t(1));
    }

    // Establish an empty inline vector with the given (sticky) resource.
    // Precondition: storage is uninitialized.
    void initialize_small_empty(cc::memory_resource const* resource)
    {
        sso_size() = 0;
        tag_word() = add_small_tag(resource);
    }

    // Move the inline elements into a fresh heap allocation of at least `min_capacity`, then switch modes.
    // Precondition: currently small.
    // `exact` requests an exact rather than exponential allocation.
    void _spill_to_heap(isize min_capacity, bool exact = false)
    {
        isize const cur = isize(sso_size());
        data_heap heap = data_heap::create_with_resource(resource());
        isize const want = min_capacity > cur ? min_capacity : cur;
        if (exact)
            heap.reserve_back_exact(want);
        else
            heap.reserve_back(want);
        for (isize i = 0; i < cur; ++i)
            heap.emplace_back_stable(cc::move(sso_ptr()[i]));
        cc::impl::destroy_objects_in_reverse(sso_ptr(), sso_ptr() + cur);

        // placement-new writes the untagged resource onto the tag word => is_small() becomes false
        ::new (static_cast<void*>(_storage + k_heap_off)) data_heap(cc::move(heap));
    }

    // Destroys the tail parked above an open insertion gap, unless it has been dismissed.
    // While the gap is open that tail is alive but sits outside the vector's size, so without this a throwing element constructor would skip its destructors.
    struct gap_guard
    {
        T* start = nullptr;
        T* end = nullptr;

        void dismiss() { start = end = nullptr; }
        ~gap_guard() { cc::impl::destroy_objects_in_reverse(start, end); }
    };

    // Shrink to `n` (n <= size()), destroying the trailing elements.
    void _shrink_to(isize n)
    {
        if (is_small())
        {
            cc::impl::destroy_objects_in_reverse(sso_ptr() + n, sso_ptr() + isize(sso_size()));
            sso_size() = u32(n);
        }
        else
            heap_ptr()->resize_down_to(n);
    }

    // Destroy the active representation (elements + any heap allocation), leaving the storage uninitialized.
    void _destroy()
    {
        if (is_small())
            cc::impl::destroy_objects_in_reverse(sso_ptr(), sso_ptr() + isize(sso_size()));
        else
            heap_ptr()->~data_heap();
    }

    // Deep-copy rhs into a fresh (uninitialized) *this.
    // Picks inline storage when the content fits.
    void _init_copy(small_vector const& rhs)
    {
        if (rhs.size() <= k_inline_cap)
        {
            initialize_small_empty(rhs.resource());
            T* dst = sso_ptr();
            cc::impl::copy_create_objects_to(dst, rhs.data(), rhs.data() + rhs.size());
            sso_size() = u32(rhs.size());
        }
        else
        {
            ::new (static_cast<void*>(_storage + k_heap_off)) data_heap(data_heap::create_with_resource(rhs.resource()));
            heap_ptr()->reserve_back(rhs.size());
            for (isize i = 0; i < rhs.size(); ++i)
                heap_ptr()->push_back_stable(rhs[i]);
        }
    }

    // Take rhs's contents into a fresh (uninitialized) *this, leaving rhs empty and inline.
    void _init_move(small_vector&& rhs) noexcept
    {
        if (rhs.is_small())
        {
            isize const n = isize(rhs.sso_size());
            initialize_small_empty(rhs.resource());
            T* dst = sso_ptr(); // move_create_objects_to advances dst by reference (needs an lvalue)
            cc::impl::move_create_objects_to(dst, rhs.sso_ptr(), rhs.sso_ptr() + n);
            sso_size() = u32(n);
            cc::impl::destroy_objects_in_reverse(rhs.sso_ptr(), rhs.sso_ptr() + n);
            rhs.sso_size() = 0;
        }
        else
        {
            // Steal the heap allocation, then reset rhs to an empty inline vector (keeping its resource).
            cc::memory_resource const* const rhs_res = rhs.resource();
            ::new (static_cast<void*>(_storage + k_heap_off)) data_heap(cc::move(*rhs.heap_ptr()));
            rhs.heap_ptr()->~data_heap();
            rhs.initialize_small_empty(rhs_res);
        }
    }
};
