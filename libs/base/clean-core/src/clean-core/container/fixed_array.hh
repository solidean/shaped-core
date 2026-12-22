#pragma once

#include <clean-core/container/impl/allocating_container.hh>

#include <utility>


// issue: feat-cc-container-equality-and-order


/// Fixed-size array of exactly N elements of type T.
/// Similar to std::array but follows clean-core conventions.
/// Trivial aggregate type - supports aggregate initialization: fixed_array<int, 3> arr = {1, 2, 3}.
/// Owns the underlying memory.
template <class T, cc::isize N>
struct cc::fixed_array
{
    static_assert(N >= 0, "fixed_array size must be non-negative");

    // members
public:
    T _data[N];

    /// Element-wise, so an aggregate holding one compares with a defaulted `==`.
    [[nodiscard]] constexpr bool operator==(fixed_array const&) const = default;

    // element access
public:
    /// Returns a reference to the element at index i.
    /// Precondition: 0 <= i < N.
    [[nodiscard]] constexpr T& operator[](isize i)
    {
        CC_ASSERT(0 <= i && i < N, "index out of bounds");
        return _data[i];
    }
    [[nodiscard]] constexpr T const& operator[](isize i) const
    {
        CC_ASSERT(0 <= i && i < N, "index out of bounds");
        return _data[i];
    }

    /// Returns a reference to the first element.
    [[nodiscard]] constexpr T& front() { return _data[0]; }
    [[nodiscard]] constexpr T const& front() const { return _data[0]; }

    /// Returns a reference to the last element.
    [[nodiscard]] constexpr T& back() { return _data[N - 1]; }
    [[nodiscard]] constexpr T const& back() const { return _data[N - 1]; }

    /// Returns a pointer to the underlying contiguous storage.
    [[nodiscard]] constexpr T* data() { return _data; }
    [[nodiscard]] constexpr T const* data() const { return _data; }

    // iterators
public:
    /// Returns a pointer to the first element.
    /// Enables range-based for loops.
    [[nodiscard]] constexpr T* begin() { return _data; }
    [[nodiscard]] constexpr T* end() { return _data + N; }
    [[nodiscard]] constexpr T const* begin() const { return _data; }
    [[nodiscard]] constexpr T const* end() const { return _data + N; }

    // sequences
public:
    /// The elements as a cc::sequence, referencing this array, or owning it when called on a temporary.
    [[nodiscard]] constexpr auto values(this auto&& self)
    {
        return cc::impl::seq_contiguous_values<(N > 0)>(cc::forward<decltype(self)>(self));
    }
    /// Whether some element equals v, by a linear scan; the same as values().contains(v).
    template <class V>
    [[nodiscard]] constexpr bool contains(V const& v) const
    {
        return values().contains(v);
    }

    /// The index sequence 0 .. size(), whose contains(i) is a bounds check.
    [[nodiscard]] constexpr auto indices() const { return cc::impl::seq_index_values<(N > 0)>(*this); }

    // queries
public:
    /// Returns the compile-time size N.
    [[nodiscard]] constexpr isize size() const { return N; }
    /// Returns true if N == 0 (compile-time constant).
    [[nodiscard]] constexpr bool empty() const { return N == 0; }

    // tuple protocol
public:
    /// Returns a reference to the I-th element.
    /// Supports std::get<I>(arr) and structured bindings.
    /// Requires 0 <= I < N (compile-time check).
    template <isize I>
    [[nodiscard]] constexpr T& get()
    {
        static_assert(0 <= I && I < N, "index out of bounds");
        return _data[I];
    }
    template <isize I>
    [[nodiscard]] constexpr T const& get() const
    {
        static_assert(0 <= I && I < N, "index out of bounds");
        return _data[I];
    }

    // hashing
public:
    /// Structural, order-dependent hash over the N elements.
    [[nodiscard]] friend constexpr u64 hash(fixed_array const& v) { return cc::make_hash_range(v); }
};

/// Specialization for N == 0 (empty array).
/// Zero-sized arrays T[0] are not valid in standard C++.
template <class T>
struct cc::fixed_array<T, 0>
{
    [[nodiscard]] constexpr bool operator==(fixed_array const&) const = default;

    // element access
public:
    /// operator[] not callable on empty array.
    [[nodiscard]] constexpr T& operator[](isize)
    {
        static_assert(false, "operator[] not available on empty fixed_array");
    }
    [[nodiscard]] constexpr T const& operator[](isize) const
    {
        static_assert(false, "operator[] not available on empty fixed_array");
    }

    /// front() not callable on empty array.
    [[nodiscard]] constexpr T& front() { static_assert(false, "front() not available on empty fixed_array"); }
    [[nodiscard]] constexpr T const& front() const
    {
        static_assert(false, "front() not available on empty fixed_array");
    }

    /// back() not callable on empty array.
    [[nodiscard]] constexpr T& back() { static_assert(false, "back() not available on empty fixed_array"); }
    [[nodiscard]] constexpr T const& back() const { static_assert(false, "back() not available on empty fixed_array"); }

    /// Returns nullptr for empty array.
    [[nodiscard]] constexpr T* data() { return nullptr; }
    [[nodiscard]] constexpr T const* data() const { return nullptr; }

    // iterators
public:
    /// Returns nullptr (begin == end for empty array).
    [[nodiscard]] constexpr T* begin() { return nullptr; }
    [[nodiscard]] constexpr T* end() { return nullptr; }
    [[nodiscard]] constexpr T const* begin() const { return nullptr; }
    [[nodiscard]] constexpr T const* end() const { return nullptr; }

    // sequences
public:
    /// The elements as a cc::sequence, referencing this array, or owning it when called on a temporary.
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
    /// Returns 0.
    [[nodiscard]] constexpr isize size() const { return 0; }
    /// Returns true.
    [[nodiscard]] constexpr bool empty() const { return true; }

    // hashing
public:
    /// Structural hash of the empty array (a fixed constant, matching make_hash_range over no elements).
    [[nodiscard]] friend constexpr u64 hash(fixed_array const& v) { return cc::make_hash_range(v); }
};

/// Specialization of std::tuple_size for fixed_array to enable structured bindings.
template <class T, cc::isize N>
struct std::tuple_size<cc::fixed_array<T, N>> : std::integral_constant<std::size_t, static_cast<std::size_t>(N)>
{
};

/// Specialization of std::tuple_element for fixed_array to enable structured bindings.
/// All elements have type T.
template <std::size_t I, class T, cc::isize N>
struct std::tuple_element<I, cc::fixed_array<T, N>>
{
    using type = T;
};
