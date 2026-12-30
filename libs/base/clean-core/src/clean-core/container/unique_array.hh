#pragma once

#include <clean-core/container/impl/allocating_container.hh>


// issue: feat-cc-container-equality-and-order
// issue: feat-cc-container-retyping
// Also not yet: resize APIs, which would be totally fine.


template <class T>
struct cc::unique_array : private cc::allocating_container<T, unique_array<T>>
{
    static_assert(std::is_object_v<T> && !std::is_const_v<T>,
                  "allocations need to refer to non-const objects, not references/functions/void");

    using base = cc::allocating_container<T, unique_array<T>>;

    // element access
public:
    using base::operator[]; // access element by index
    using base::back;       // access last element
    using base::data;       // get pointer to underlying storage
    using base::front;      // access first element

    // iterators
public:
    using base::begin; // get pointer to first element
    using base::end;   // get pointer to one past last element

    // sequences
public:
    using base::contains; // whether some element equals v, by a linear scan
    using base::indices;  // index sequence 0 .. size()
    using base::values;   // the elements as a cc::sequence (owns the array when called on a temporary)

    // queries
public:
    using base::empty;      // check if array is empty
    using base::size;       // get number of elements
    using base::size_bytes; // get total size in bytes

    // factories
public:
    using base::create_copy_of;         // create deep copy from span
    using base::create_defaulted;       // create with default-constructed elements
    using base::create_filled;          // create with copies of a value
    using base::create_from_allocation; // create from existing allocation
    using base::create_uninitialized;   // create with uninitialized memory
    using base::create_with_resource;   // create empty with specified memory resource

    // content mutation
public:
    using base::fill; // fill all elements with value

    // allocation management
public:
    using base::extract_allocation; // extract underlying allocation

    // unique_array has move-only semantics
    using base::base; // inherit constructors (including initializer_list)
    unique_array() = default;
    ~unique_array() = default;
    unique_array(unique_array&&) = default;
    unique_array& operator=(unique_array&&) = default;
    unique_array(unique_array const&) = delete;
    unique_array& operator=(unique_array const&) = delete;

    /// Structural, order-dependent hash over the elements (it's unique_ for ownership, not identity).
    [[nodiscard]] friend u64 hash(unique_array const& v) { return cc::make_hash_range(v); }

    friend base;

private:
    static constexpr bool uses_capacity_front = false;
};
