#pragma once

#include <clean-simd/kernel.hh>

// `cimd::local`, in a header of its own and not part of all.hh: it names another kernel in every TU whose flags differ.

namespace cimd
{
/// The best kernel this TU's flags allow.
///
/// It differs between TUs compiled with different flags, so it belongs in code that runs where it was built.
/// A header shared between TUs, as a dispatched one is, must not name it: it takes `K` as a template parameter instead.
#if CIMD_HAS_AVX512
using local = avx512;
#elif CIMD_HAS_AVX2
using local = avx2;
#elif CIMD_HAS_SSE42
using local = sse42;
#elif CIMD_HAS_SSE2
using local = sse2;
#elif CIMD_HAS_NEON
using local = neon;
#elif CIMD_HAS_SIMD128
using local = simd128;
#else
using local = scalar;
#endif
} // namespace cimd
