// A const row_major local, initialized from literals, stored into a row_major field of a structured buffer.
// DXC stores its columns where its rows belong; run.py reads the stores back from the DXIL text.
//
// QUALIFIER: what the local is declared with, `const row_major` as written.
// FROM_BUFFER: initialize it from a buffer's values instead of literals.

#ifndef QUALIFIER
#define QUALIFIER const row_major
#endif

struct record
{
    row_major float3x4 m;
};

StructuredBuffer<float4> source : register(t0);
RWStructuredBuffer<record> target : register(u0);

[numthreads(1, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
#if FROM_BUFFER
    QUALIFIER float3x4 m = float3x4(source[0], source[1], source[2]);
#else
    QUALIFIER float3x4 m = float3x4(float4(1, 0, 0, 4), float4(0, 1, 0, 0), float4(0, 0, 1, 2));
#endif
    target[id.x].m = m;
}
