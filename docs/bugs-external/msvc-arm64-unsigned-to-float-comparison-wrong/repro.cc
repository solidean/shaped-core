// MSVC arm64: a float comparison of a uint converted to a float disagrees with the same comparison done on the integer,
// for every uint of some slices of [0, 2^32) and not others.
// Standalone: the C++ standard library alone.
// Prints one line a slice, and exits 1 when any slice disagrees.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#if defined(_MSC_VER) && !defined(__clang__)
#define REPRO_NOINLINE __declspec(noinline)
#else
#define REPRO_NOINLINE __attribute__((noinline))
#endif

namespace
{
enum class op
{
    fle,
    flt,
    fge,
    fgt,
    feq,
    fne
};

/// `x code c` for an integer `x`, as a comparison of `x` with a bound, or a value decided for every integer.
struct integer_comparison
{
    bool decided = false;
    bool value = false;
    op code = op::fle;
    int64_t bound = 0;
};

/// What a float comparison of an integer with `c` is as an integer comparison: the floor or the ceiling of `c`.
/// Not inlined, as the original lies in another library and so is opaque to the caller.
REPRO_NOINLINE integer_comparison integer_comparison_of(op code, bool is_signed, float c)
{
    auto const lo = is_signed ? -2147483648.0 : 0.0;
    auto const hi = is_signed ? 2147483647.0 : 4294967295.0;
    auto const f = std::floor(double(c));
    auto const k = std::ceil(double(c));
    auto const whole = f == k;
    switch (code)
    {
    case op::fle:
        return f < lo ? integer_comparison{.decided = true, .value = false} : integer_comparison{.code = op::fle, .bound = int64_t(f)};
    case op::flt:
        return k <= lo ? integer_comparison{.decided = true, .value = false} : integer_comparison{.code = op::flt, .bound = int64_t(k)};
    case op::fge:
        return k <= lo ? integer_comparison{.decided = true, .value = true} : integer_comparison{.code = op::fge, .bound = int64_t(k)};
    case op::fgt:
        return f < lo ? integer_comparison{.decided = true, .value = true} : integer_comparison{.code = op::fgt, .bound = int64_t(f)};
    case op::feq:
        return !whole || f < lo || f > hi ? integer_comparison{.decided = true, .value = false}
                                          : integer_comparison{.code = op::feq, .bound = int64_t(f)};
    default:
        return !whole || f < lo || f > hi ? integer_comparison{.decided = true, .value = true}
                                          : integer_comparison{.code = op::fne, .bound = int64_t(f)};
    }
}

template <class T>
bool compared(op code, T x, T c)
{
    switch (code)
    {
    case op::fle:
        return x <= c;
    case op::flt:
        return x < c;
    case op::fge:
        return x >= c;
    case op::fgt:
        return x > c;
    case op::feq:
        return x == c;
    default:
        return x != c;
    }
}

bool integer_compared(integer_comparison const& made, int64_t i)
{
    if (made.decided)
        return made.value;
    switch (made.code)
    {
    case op::fle:
        return i <= made.bound;
    case op::flt:
        return i < made.bound;
    case op::fge:
        return i >= made.bound;
    case op::fgt:
        return i > made.bound;
    case op::feq:
        return i == made.bound;
    default:
        return i != made.bound;
    }
}

constexpr op k_compares[] = {op::fle, op::flt, op::fge, op::fgt, op::feq, op::fne};

uint32_t bits_of(float x)
{
    auto b = uint32_t(0);
    std::memcpy(&b, &x, sizeof(b));
    return b;
}

/// The integers whose offset from the type's least lies in `[slice * 2^28, (slice + 1) * 2^28)`, a stride through them,
/// each compared as a float and as an integer with every constant and comparison: the wrong ones counted.
int64_t check_int_slice(int64_t slice)
{
    constexpr float constants[] = {0.0f, -0.0f, 7.0f, 7.5f, -7.5f, 0.3f, -0.3f, 8388607.5f, 16777215.0f, -16777215.0f};
    struct pair
    {
        float constant = 0.0f;
        op code = op::fle;
        integer_comparison made;
        int64_t wrong = 0;
        int64_t first = 0;
    };
    auto total = int64_t(0);
    for (auto const is_signed : {true, false})
    {
        auto pairs = std::vector<pair>();
        for (auto const c : constants)
            for (auto const code : k_compares)
                pairs.push_back({.constant = c, .code = code, .made = integer_comparison_of(code, is_signed, c)});
        auto const type_least = is_signed ? int64_t(-2147483648) : int64_t(0);
        auto const least = type_least + slice * (int64_t(1) << 28);
        auto const greatest = least + (int64_t(1) << 28) - 1;
        auto const visit = [&](int64_t i)
        {
            auto const converted = is_signed ? float(int32_t(i)) : float(uint32_t(i));
            for (auto& p : pairs)
                if (compared(p.code, converted, p.constant) != integer_compared(p.made, i) && p.wrong++ == 0)
                    p.first = i;
        };
        auto const range = [&](int64_t from, int64_t to, int64_t step)
        {
            for (auto i = from > least ? from : least; i <= (to < greatest ? to : greatest); i += step)
                visit(i);
        };
        for (auto const centre : {int64_t(0), int64_t(16777216), int64_t(-16777216)})
            range(centre - 4096, centre + 4096, 1);
        range(least, greatest, 4093);
        visit(greatest);
        for (auto const& p : pairs)
        {
            if (p.wrong == 0)
                continue;
            if (total == 0)
            {
                auto const i = p.first;
                auto const converted = is_signed ? float(int32_t(i)) : float(uint32_t(i));
                std::printf("  slice %2lld %s: first wrong %lld, converted %.1f (bits 0x%08x), constant %g, code %d: "
                            "as floats %d, as integers %d\n",
                            (long long)slice, is_signed ? "int " : "uint", (long long)i, double(converted),
                            unsigned(bits_of(converted)), double(p.constant), int(p.code),
                            int(compared(p.code, converted, p.constant)), int(integer_compared(p.made, i)));
            }
            total += p.wrong;
        }
    }
    return total;
}

// One function a slice, each reached through a pointer as a test runner reaches its tests.
REPRO_NOINLINE int64_t slice_0() { return check_int_slice(0); }
REPRO_NOINLINE int64_t slice_1() { return check_int_slice(1); }
REPRO_NOINLINE int64_t slice_2() { return check_int_slice(2); }
REPRO_NOINLINE int64_t slice_3() { return check_int_slice(3); }
REPRO_NOINLINE int64_t slice_4() { return check_int_slice(4); }
REPRO_NOINLINE int64_t slice_5() { return check_int_slice(5); }
REPRO_NOINLINE int64_t slice_6() { return check_int_slice(6); }
REPRO_NOINLINE int64_t slice_7() { return check_int_slice(7); }
REPRO_NOINLINE int64_t slice_8() { return check_int_slice(8); }
REPRO_NOINLINE int64_t slice_9() { return check_int_slice(9); }
REPRO_NOINLINE int64_t slice_10() { return check_int_slice(10); }
REPRO_NOINLINE int64_t slice_11() { return check_int_slice(11); }
REPRO_NOINLINE int64_t slice_12() { return check_int_slice(12); }
REPRO_NOINLINE int64_t slice_13() { return check_int_slice(13); }
REPRO_NOINLINE int64_t slice_14() { return check_int_slice(14); }
REPRO_NOINLINE int64_t slice_15() { return check_int_slice(15); }

using slice_fn = int64_t (*)();
slice_fn volatile const k_slices[] = {slice_0, slice_1, slice_2,  slice_3,  slice_4,  slice_5,  slice_6,  slice_7,
                                      slice_8, slice_9, slice_10, slice_11, slice_12, slice_13, slice_14, slice_15};
} // namespace

int main()
{
    auto wrong_slices = 0;
    for (auto s = 0; s < 16; ++s)
    {
        auto const wrong = k_slices[s]();
        std::printf("slice %2d: %lld wrong\n", s, (long long)wrong);
        wrong_slices += wrong != 0 ? 1 : 0;
    }
    std::printf("%s: %d of 16 slices disagree\n", wrong_slices != 0 ? "REPRODUCED" : "not reproduced", wrong_slices);
    return wrong_slices != 0 ? 1 : 0;
}
