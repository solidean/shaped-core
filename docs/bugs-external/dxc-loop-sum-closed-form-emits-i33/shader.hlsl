// A loop summing its own counter, which LLVM's loop passes replace by the closed form n * (n - 1) / 2.
// run.py varies one ingredient at a time through these macros.
RWStructuredBuffer<int> buf : register(u0);

#ifndef COUNTER
#define COUNTER int
#endif

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    COUNTER n = COUNTER(buf[id.x]);
    int sum = 0;
    for (COUNTER k = 0; k < n; ++k)
    {
#if STEP == 1
        sum = sum * 3 + int(k); // no closed form
#elif STEP == 2
        sum += 1; // a closed form of degree one, n
#else
        sum += int(k);
#endif
    }
    buf[id.x] = sum;
}
