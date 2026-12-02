#include "float_environment.hh"

#if defined(_M_X64) || defined(__x86_64__) || defined(_M_IX86) || defined(__i386__)
#include <xmmintrin.h>
#define SGL_FLOAT_ENVIRONMENT_SSE 1
#elif defined(_M_ARM64)
#include <intrin.h>
#define SGL_FLOAT_ENVIRONMENT_MSVC_ARM64 1
#elif defined(__aarch64__)
#define SGL_FLOAT_ENVIRONMENT_AARCH64 1
#endif

namespace
{
#if defined(SGL_FLOAT_ENVIRONMENT_SSE)
// MXCSR's power-on value: every exception masked, rounding to nearest, neither flush to zero nor denormals are zero
constexpr sgl::u32 k_default_mxcsr = 0x1f80u;
#elif defined(SGL_FLOAT_ENVIRONMENT_MSVC_ARM64) || defined(SGL_FLOAT_ENVIRONMENT_AARCH64)
// FPCR at 0: rounding to nearest, no flush to zero of floats or halves, IEEE halves, NaNs propagated, no trap enabled
constexpr sgl::u64 k_default_fpcr = 0;
#endif
} // namespace

sgl::ieee_float_scope::ieee_float_scope()
{
#if defined(SGL_FLOAT_ENVIRONMENT_SSE)
    _saved = _mm_getcsr();
    _mm_setcsr(k_default_mxcsr);
#elif defined(SGL_FLOAT_ENVIRONMENT_MSVC_ARM64)
    _saved = u64(_ReadStatusReg(ARM64_FPCR));
    _WriteStatusReg(ARM64_FPCR, __int64(k_default_fpcr));
#elif defined(SGL_FLOAT_ENVIRONMENT_AARCH64)
    auto saved = u64(0);
    __asm__ __volatile__("mrs %0, fpcr" : "=r"(saved));
    _saved = saved;
    __asm__ __volatile__("msr fpcr, %0" : : "r"(k_default_fpcr));
#endif
}

sgl::ieee_float_scope::~ieee_float_scope()
{
#if defined(SGL_FLOAT_ENVIRONMENT_SSE)
    _mm_setcsr(u32(_saved));
#elif defined(SGL_FLOAT_ENVIRONMENT_MSVC_ARM64)
    _WriteStatusReg(ARM64_FPCR, __int64(_saved));
#elif defined(SGL_FLOAT_ENVIRONMENT_AARCH64)
    __asm__ __volatile__("msr fpcr, %0" : : "r"(_saved));
#else
    // no state to restore
    (void)_saved;
#endif
}
