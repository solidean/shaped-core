#pragma once

// Every clean-simd type, for every kernel this TU's flags allow.
// `cimd::local` is not in it: it differs between TUs, so code that wants it includes <clean-simd/local.hh>.

#include <clean-simd/generated/avx2.hh>
#include <clean-simd/generated/avx512.hh>
#include <clean-simd/generated/fixed/f32.hh>
#include <clean-simd/generated/fixed/f64.hh>
#include <clean-simd/generated/fixed/i16.hh>
#include <clean-simd/generated/fixed/i32.hh>
#include <clean-simd/generated/fixed/i64.hh>
#include <clean-simd/generated/fixed/i8.hh>
#include <clean-simd/generated/fixed/masks.hh>
#include <clean-simd/generated/fixed/u16.hh>
#include <clean-simd/generated/fixed/u32.hh>
#include <clean-simd/generated/fixed/u64.hh>
#include <clean-simd/generated/fixed/u8.hh>
#include <clean-simd/generated/neon.hh>
#include <clean-simd/generated/scalar.hh>
#include <clean-simd/generated/simd128.hh>
#include <clean-simd/generated/sse2.hh>
#include <clean-simd/generated/sse42.hh>
#include <clean-simd/kernel.hh>
#include <clean-simd/simd.hh>
