#pragma once

#include <clean-core/common/assert.hh>
#include <clean-core/common/hash.hh>
#include <clean-core/common/utility.hh>
#include <clean-core/fwd.hh>
#include <clean-core/sequence/source.hh>

#include <initializer_list>
#include <type_traits>
#include <utility>

/// Non-owning view over a contiguous sequence of T, similar to std::span.
/// Stores a pointer and runtime size.
/// Trivially copyable regardless of T's triviality.
/// Does not own the underlying memory; caller must ensure the referenced data outlives the span.
/// See [containers](../../../docs/containers.md) for the bounds-checking and lifetime contracts shared with the other views.
template <class T>
struct cc::span
{
    // construction
public:
    /// Default span is empty: data() == nullptr, size() == 0.
    constexpr span() = default;

    // keep triviality
    constexpr span(span const&) = default;
    constexpr span(span&&) = default;
    constexpr span& operator=(span const&) = default;
    constexpr span& operator=(span&&) = default;
    constexpr ~span() = default;

    /// Creates a span viewing [ptr, ptr+size).
    /// Precondition: size >= 0.
    constexpr explicit span(T* ptr, isize size) : _data(ptr), _size(size)
    {
        CC_ASSERT(size >= 0, "span size must be non-negative");
    }

    /// Creates a span viewing [begin, end).
    /// Precondition: begin <= end.
    constexpr explicit span(T* begin, T* end) : _data(begin), _size(end - begin)
    {
        CC_ASSERT(begin <= end, "invalid pointer range");
    }

    /// Creates a span from an initializer_list.
    /// Only available when T is const; allows calling foo({1, 2, 3}) for foo(span<int const>).
    /// WARNING: initializer_list temporaries are destroyed at the end of the full expression.
    /// Safe ONLY as an immediate function argument: foo({1, 2, 3}).
    /// NEVER assign to a variable: auto s = span<int const>{1, 2, 3}; // DANGLING!
    constexpr span(std::initializer_list<std::remove_const_t<T>> init)
        requires std::is_const_v<T>
      : _data(init.begin()), _size(static_cast<isize>(init.size()))
    {
    }

    /// Creates a span viewing the entire C array.
    /// Deduces size N from array type; implicit conversion allowed.
    template <std::size_t N>
    constexpr span(T (&arr)[N]) : _data(arr), _size(static_cast<isize>(N))
    {
    }

    /// Creates a span from any container providing .data() and .size().
    /// The span does not own the container; the container must outlive the span.
    /// Passing a temporary container is safe when the span is used immediately (e.g., function argument).
    template <class Container>
        requires requires(Container&& c) {
            { c.data() } -> std::convertible_to<T*>;
            { c.size() } -> std::convertible_to<isize>;
        }
    constexpr span(Container&& c) : _data(c.data()), _size(static_cast<isize>(c.size()))
    {
    }

    // element access
public:
    /// Returns a reference to the element at index i.
    /// Precondition: 0 <= i < size().
    [[nodiscard]] constexpr T& operator[](isize i) const
    {
        CC_ASSERT(0 <= i && i < _size, "index out of bounds");
        return _data[i];
    }

    /// Returns a reference to the first element.
    /// Precondition: !empty().
    [[nodiscard]] constexpr T& front() const
    {
        CC_ASSERT(_size > 0, "front() called on empty span");
        return _data[0];
    }

    /// Returns a reference to the last element.
    /// Precondition: !empty().
    [[nodiscard]] constexpr T& back() const
    {
        CC_ASSERT(_size > 0, "back() called on empty span");
        return _data[_size - 1];
    }

    /// Returns a pointer to the underlying contiguous storage.
    /// May be nullptr if the span is default-constructed or empty.
    [[nodiscard]] constexpr T* data() const { return _data; }

    // iterators
public:
    /// Returns a pointer to the first element; nullptr if empty.
    /// Enables range-based for loops.
    [[nodiscard]] constexpr T* begin() const { return _data; }
    /// Returns a pointer to one past the last element.
    [[nodiscard]] constexpr T* end() const { return _data + _size; }

    // sequences
public:
    /// The viewed elements as a cc::sequence; it references the storage, not this span.
    [[nodiscard]] constexpr auto values() const
    {
        return cc::sequence<cc::impl::span_source<T>>(cc::impl::span_source<T>(_data, _data + _size));
    }

    /// Whether some element equals v, by a linear scan; the same as values().contains(v).
    template <class V>
    [[nodiscard]] constexpr bool contains(V const& v) const
    {
        return values().contains(v);
    }

    /// The index sequence 0 .. size(), whose contains(i) is a bounds check.
    [[nodiscard]] constexpr auto indices() const
    {
        using source = typename cc::impl::seq_dependent<T, cc::impl::iota_source>::type;
        return cc::sequence<source>(source(0, _size));
    }

    // queries
public:
    /// Returns the number of elements in the span.
    [[nodiscard]] constexpr isize size() const { return _size; }
    /// Returns the total size of the viewed elements in bytes (size() * sizeof(T)).
    [[nodiscard]] constexpr isize size_bytes() const { return _size * isize(sizeof(T)); }
    /// Returns true if size() == 0.
    [[nodiscard]] constexpr bool empty() const { return _size == 0; }

    /// Returns true if offset designates a valid suffix subspan, i.e. 0 <= offset <= size().
    /// If this returns true, subspan(offset) will not trip its range assertion.
    [[nodiscard]] constexpr bool is_subspan(isize offset) const { return 0 <= offset && offset <= _size; }

    /// Returns true if r designates a valid subspan, i.e. r.offset >= 0 && r.offset + r.size <= size().
    /// Precondition (asserted even here): r.size >= 0.
    [[nodiscard]] constexpr bool is_subspan(offset_size r) const
    {
        CC_ASSERT(r.size >= 0, "subspan size must be non-negative");
        return r.offset >= 0 && r.offset + r.size <= _size;
    }

    /// Returns true if r designates a valid subspan, i.e. r.start >= 0 && r.end <= size().
    /// Precondition (asserted even here): r.end >= r.start.
    [[nodiscard]] constexpr bool is_subspan(start_end r) const
    {
        CC_ASSERT(r.end >= r.start, "subspan end must not precede start");
        return r.start >= 0 && r.end <= _size;
    }

    // subspans
public:
    /// Returns the subspan [offset, size()).
    /// Precondition: 0 <= offset <= size() (see is_subspan).
    [[nodiscard]] constexpr span subspan(isize offset) const
    {
        CC_ASSERT(is_subspan(offset), "subspan offset out of range");
        return span(_data + offset, _size - offset);
    }

    /// Returns the subspan [r.offset, r.offset + r.size).
    /// Precondition: r.size >= 0 && is_subspan(r).
    [[nodiscard]] constexpr span subspan(offset_size r) const
    {
        CC_ASSERT(is_subspan(r), "subspan range out of bounds");
        return span(_data + r.offset, r.size);
    }

    /// Returns the subspan [r.start, r.end).
    /// Precondition: r.end >= r.start && is_subspan(r).
    [[nodiscard]] constexpr span subspan(start_end r) const
    {
        CC_ASSERT(is_subspan(r), "subspan range out of bounds");
        return span(_data + r.start, r.end - r.start);
    }

    /// Like subspan(offset) but clamps offset into [0, size()] instead of asserting.
    [[nodiscard]] constexpr span subspan_clamped(isize offset) const
    {
        offset = cc::clamp(offset, isize(0), _size);
        return span(_data + offset, _size - offset);
    }

    /// Like subspan(offset_size) but clamps the range into [0, size()] instead of asserting.
    /// Precondition (asserted even here): r.size >= 0.
    [[nodiscard]] constexpr span subspan_clamped(offset_size r) const
    {
        CC_ASSERT(r.size >= 0, "subspan size must be non-negative");
        auto const offset = cc::clamp(r.offset, isize(0), _size);
        auto const size = cc::min(r.size, _size - offset);
        return span(_data + offset, size);
    }

    /// Like subspan(start_end) but clamps the range into [0, size()] instead of asserting.
    /// Precondition (asserted even here): r.end >= r.start.
    [[nodiscard]] constexpr span subspan_clamped(start_end r) const
    {
        CC_ASSERT(r.end >= r.start, "subspan end must not precede start");
        auto const start = cc::clamp(r.start, isize(0), _size);
        auto const end = cc::clamp(r.end, start, _size);
        return span(_data + start, end - start);
    }

    // leading / trailing subspans
public:
    /// Returns the leading n elements, i.e. the subspan [0, n).
    /// Precondition: 0 <= n <= size().
    [[nodiscard]] constexpr span first_n(isize n) const
    {
        CC_ASSERT(is_subspan(n), "first_n count out of range");
        return span(_data, n);
    }

    /// Returns the trailing n elements, i.e. the subspan [size() - n, size()).
    /// Precondition: 0 <= n <= size().
    [[nodiscard]] constexpr span last_n(isize n) const
    {
        CC_ASSERT(is_subspan(n), "last_n count out of range");
        return span(_data + (_size - n), n);
    }

    /// Like first_n(n) but clamps n into [0, size()] instead of asserting.
    [[nodiscard]] constexpr span first_n_clamped(isize n) const
    {
        n = cc::clamp(n, isize(0), _size);
        return span(_data, n);
    }

    /// Like last_n(n) but clamps n into [0, size()] instead of asserting.
    [[nodiscard]] constexpr span last_n_clamped(isize n) const
    {
        n = cc::clamp(n, isize(0), _size);
        return span(_data + (_size - n), n);
    }

    // reinterpretation
public:
    /// Reinterprets the viewed bytes as a span of U.
    /// U and T must be trivially copyable, and sizeof(T) must be divisible by sizeof(U) so the element count is always exact.
    /// Must not cast away const: `T const` reinterprets only to `U const`.
    /// Use try_reinterpret_as for the general case.
    template <class U>
    [[nodiscard]] cc::span<U> reinterpret_as() const
    {
        static_assert(std::is_trivially_copyable_v<std::remove_const_t<T>>, "reinterpret_as requires trivially "
                                                                            "copyable T");
        static_assert(std::is_trivially_copyable_v<std::remove_const_t<U>>, "reinterpret_as requires trivially "
                                                                            "copyable U");
        static_assert(std::is_const_v<U> || !std::is_const_v<T>, "reinterpret_as must not cast away const");
        static_assert(sizeof(T) % sizeof(U) == 0, "reinterpret_as needs sizeof(T) divisible by sizeof(U); use "
                                                  "try_reinterpret_as");
        return cc::span<U>(reinterpret_cast<U*>(_data), _size * isize(sizeof(T)) / isize(sizeof(U)));
    }

    /// Like reinterpret_as but works for any size: returns nullopt when the total byte
    /// size is not divisible by sizeof(U). U and T must be trivially copyable; must not cast away const.
    template <class U>
    [[nodiscard]] cc::optional<cc::span<U>> try_reinterpret_as() const
    {
        static_assert(std::is_trivially_copyable_v<std::remove_const_t<T>>, "try_reinterpret_as requires trivially "
                                                                            "copyable T");
        static_assert(std::is_trivially_copyable_v<std::remove_const_t<U>>, "try_reinterpret_as requires trivially "
                                                                            "copyable U");
        static_assert(std::is_const_v<U> || !std::is_const_v<T>, "try_reinterpret_as must not cast away const");
        auto const total = _size * isize(sizeof(T));
        if (total % isize(sizeof(U)) != 0)
            return {}; // empty optional; avoids a non-dependent cc::nullopt lookup before optional is included
        return cc::span<U>(reinterpret_cast<U*>(_data), total / isize(sizeof(U)));
    }

    /// Reinterprets the viewed elements as immutable raw bytes.
    [[nodiscard]] cc::span<cc::byte const> as_bytes() const { return reinterpret_as<cc::byte const>(); }
    /// Reinterprets the viewed elements as mutable raw bytes; only available for non-const T.
    [[nodiscard]] cc::span<cc::byte> as_mutable_bytes() const { return reinterpret_as<cc::byte>(); }

    // hashing
public:
    /// Structural, order-dependent hash over the viewed elements (by content, not pointer/extent identity).
    [[nodiscard]] friend constexpr u64 hash(span const& s) { return cc::make_hash_range(s); }

    // members
private:
    T* _data = nullptr;
    isize _size = 0;
};

namespace cc
{
/// Byte view over any container exposing data()/size(); elements must be trivially copyable.
template <class ContainerT>
    requires requires(ContainerT const& c) {
        c.data();
        c.size();
        requires std::is_pointer_v<decltype(c.data())>;
    }
[[nodiscard]] auto as_bytes(ContainerT const& c)
{
    return cc::span<std::remove_pointer_t<decltype(c.data())>>(c).as_bytes();
}

/// Mutable byte view over a non-const container exposing data()/size(); elements must be trivially copyable.
template <class ContainerT>
    requires requires(ContainerT& c) {
        c.data();
        c.size();
        requires std::is_pointer_v<decltype(c.data())>;
    }
[[nodiscard]] auto as_mutable_bytes(ContainerT& c)
{
    return cc::span<std::remove_pointer_t<decltype(c.data())>>(c).as_mutable_bytes();
}
} // namespace cc

/// Non-owning view over a contiguous sequence of exactly N elements of type T.
/// Similar to span but with compile-time fixed size N.
/// Trivially copyable regardless of T's triviality.
/// Does not own the underlying memory; caller must ensure the referenced data outlives the span.
/// Supports tuple protocol for structured bindings and std::get.
template <class T, cc::isize N>
struct cc::fixed_span
{
    static_assert(N >= 0, "fixed_span size must be non-negative");

    // construction
public:
    /// Default constructor only available when N == 0; otherwise use a data source.
    constexpr fixed_span()
        requires(N == 0)
    = default;
    /// nullptr fixed_span is unreasonable; N elements cannot exist at nullptr.
    constexpr fixed_span(nullptr_t) = delete;

    // keep triviality
    constexpr fixed_span(fixed_span const&) = default;
    constexpr fixed_span(fixed_span&&) = default;
    constexpr fixed_span& operator=(fixed_span const&) = default;
    constexpr fixed_span& operator=(fixed_span&&) = default;
    constexpr ~fixed_span() = default;

    /// Creates a fixed_span viewing [ptr, ptr+N).
    /// The caller must ensure ptr points to at least N contiguous elements.
    constexpr explicit fixed_span(T* ptr) : _data(ptr) {}

    /// Creates a fixed_span viewing [ptr, ptr+N).
    /// Precondition: size == N.
    constexpr explicit fixed_span(T* ptr, isize size) : _data(ptr) { CC_ASSERT(size == N, "fixed_span size mismatch"); }

    /// Creates a fixed_span viewing [begin, end).
    /// Precondition: end - begin == N.
    constexpr explicit fixed_span(T* begin, T* end) : _data(begin)
    {
        CC_ASSERT(end - begin == N, "invalid pointer range for fixed_span");
    }

    /// Creates a fixed_span from an initializer_list.
    /// Only available when T is const.
    /// Precondition: init.size() == N.
    /// WARNING: initializer_list temporaries are destroyed at the end of the full expression.
    /// Safe ONLY as an immediate function argument: foo({1, 2, 3}).
    /// NEVER assign to a variable: auto s = fixed_span<int const, 3>{1, 2, 3}; // DANGLING!
    constexpr explicit fixed_span(std::initializer_list<std::remove_const_t<T>> init)
        requires std::is_const_v<T>
      : _data(init.begin())
    {
        CC_ASSERT(static_cast<isize>(init.size()) == N, "initializer_list size mismatch");
    }

    /// Creates a fixed_span viewing the entire C array.
    /// Static assertion ensures M == N.
    template <std::size_t M>
    constexpr fixed_span(T (&arr)[M]) : _data(arr)
    {
        static_assert(M == static_cast<std::size_t>(N), "C array size must match fixed_span size");
    }

    /// Creates a fixed_span from any container providing .data() and .size().
    /// The span does not own the container; the container must outlive the span.
    /// Precondition: c.size() == N.
    /// Passing a temporary container is safe when the span is used immediately (e.g., function argument).
    template <class Container>
        requires requires(Container&& c) {
            { c.data() } -> std::convertible_to<T*>;
            { c.size() } -> std::convertible_to<isize>;
        }
    constexpr explicit fixed_span(Container&& c) : _data(c.data())
    {
        CC_ASSERT(static_cast<isize>(c.size()) == N, "container size mismatch");
    }

    // element access
public:
    /// Returns a reference to the element at index i.
    /// Precondition: 0 <= i < N.
    [[nodiscard]] constexpr T& operator[](isize i) const
    {
        CC_ASSERT(0 <= i && i < N, "index out of bounds");
        return _data[i];
    }

    /// Returns a reference to the first element.
    /// Requires N > 0 (compile-time check).
    [[nodiscard]] constexpr T& front() const
    {
        static_assert(N > 0, "front() not available on empty fixed_span");
        return _data[0];
    }

    /// Returns a reference to the last element.
    /// Requires N > 0 (compile-time check).
    [[nodiscard]] constexpr T& back() const
    {
        static_assert(N > 0, "back() not available on empty fixed_span");
        return _data[N - 1];
    }

    /// Returns a pointer to the underlying contiguous storage.
    /// May be nullptr if default-constructed.
    [[nodiscard]] constexpr T* data() const { return _data; }

    // iterators
public:
    /// Returns a pointer to the first element; nullptr if default-constructed.
    /// Enables range-based for loops.
    [[nodiscard]] constexpr T* begin() const { return _data; }
    /// Returns a pointer to one past the last element.
    [[nodiscard]] constexpr T* end() const { return _data + N; }

    // sequences
public:
    /// The viewed elements as a cc::sequence, non-empty at compile time when N > 0.
    [[nodiscard]] constexpr auto values() const
    {
        using source = cc::impl::span_source<T>;
        if constexpr (N > 0)
            return cc::sequence<cc::impl::non_empty_source<source>>(
                cc::impl::non_empty_source<source>(source(_data, _data + N)));
        else
            return cc::sequence<source>(source(_data, _data + N));
    }

    /// Whether some element equals v, by a linear scan; the same as values().contains(v).
    template <class V>
    [[nodiscard]] constexpr bool contains(V const& v) const
    {
        return values().contains(v);
    }

    /// The index sequence 0 .. N, non-empty at compile time when N > 0.
    [[nodiscard]] constexpr auto indices() const
    {
        using source = typename cc::impl::seq_dependent<T, cc::impl::iota_source>::type;
        if constexpr (N > 0)
            return cc::sequence<cc::impl::non_empty_source<source>>(cc::impl::non_empty_source<source>(source(0, N)));
        else
            return cc::sequence<source>(source(0, N));
    }

    // queries
public:
    /// Returns the compile-time size N.
    [[nodiscard]] constexpr isize size() const { return N; }
    /// Returns true if N == 0 (compile-time constant).
    [[nodiscard]] constexpr bool empty() const { return N == 0; }

    // tuple protocol
public:
    /// Returns a reference to the I-th element.
    /// Supports std::get<I>(span) and structured bindings.
    /// Requires 0 <= I < N (compile-time check).
    template <isize I>
    [[nodiscard]] constexpr T& get() const
    {
        static_assert(0 <= I && I < N, "index out of bounds");
        return _data[I];
    }

    // hashing
public:
    /// Structural, order-dependent hash over the N viewed elements (by content).
    [[nodiscard]] friend constexpr u64 hash(fixed_span const& s) { return cc::make_hash_range(s); }

    // members
private:
    T* _data = nullptr;
};

/// Specialization of std::tuple_size for fixed_span to enable structured bindings.
template <class T, cc::isize N>
struct std::tuple_size<cc::fixed_span<T, N>> : std::integral_constant<std::size_t, static_cast<std::size_t>(N)>
{
};

/// Specialization of std::tuple_element for fixed_span to enable structured bindings.
/// All elements have type T.
template <std::size_t I, class T, cc::isize N>
struct std::tuple_element<I, cc::fixed_span<T, N>>
{
    using type = T;
};

// span and fixed_span are borrow ranges: their validity is independent of the view object.
namespace cc
{
template <class T>
inline constexpr bool enable_borrowed_range<span<T>> = true;
template <class T, isize N>
inline constexpr bool enable_borrowed_range<fixed_span<T, N>> = true;
} // namespace cc

// Deferred include (breaks the span <-> optional cycle): try_reinterpret_as returns
// cc::optional<span<U>>. optional.hh includes span.hh, so we pull it in only after span
// is fully defined; the dependent return type is not instantiated until first use.
#include <clean-core/error/optional.hh>

// Deferred for the same reason: values() and indices() return a cc::sequence, which needs optional.
#include <clean-core/sequence/sequence.hh>
