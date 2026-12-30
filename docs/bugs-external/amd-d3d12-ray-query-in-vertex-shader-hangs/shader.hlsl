// The same inline ray query from a compute, a vertex and a pixel shader: each ray's answer is 1 for a hit and 2 for a miss.

RaytracingAccelerationStructure world : register(t0);
RWStructuredBuffer<uint> answers : register(u0);
cbuffer constants : register(b0)
{
    uint rays;
    // 0 leaves the query in the shader and never runs it, every answer then 2
    uint trace;
    // the first ray of this draw, which SV_VertexID leaves out
    uint first;
};

uint hashed(uint v)
{
    uint const state = v * 747796405u + 2891336453u;
    uint const word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}
float unit(uint v) { return float(hashed(v) >> 8) / 16777216.0; }

uint answer_of(uint i)
{
    if (trace == 0)
        return 2;
    // straight up from a random point under the scene
    RayDesc ray;
    ray.Origin = float3(unit(2 * i), -1, unit(2 * i + 1));
    ray.Direction = float3(0, 1, 0);
    ray.TMin = 0;
    ray.TMax = 1000;
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
    q.TraceRayInline(world, RAY_FLAG_NONE, 0xFF, ray);
    q.Proceed();
    return q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 1 : 2;
}

[numthreads(64, 1, 1)] void cs_main(uint3 id : SV_DispatchThreadID)
{
    if (id.x < rays)
        answers[id.x] = answer_of(id.x);
}

// a point a ray, each on its own pixel of a target of 64 x 64
float4 pixel_of(uint i)
{
    float2 const pixel = float2(i % 64, i / 64) + 0.5;
    return float4(pixel.x / 32 - 1, 1 - pixel.y / 32, 0, 1);
}

struct varyings
{
    float4 position : SV_Position;
    nointerpolation uint value : VALUE;
};

// the vertex shader traces, and its pixel shader hands the answer on
varyings vs_traces(uint i : SV_VertexID)
{
    varyings const o = {pixel_of(first + i), answer_of(first + i)};
    return o;
}
uint ps_hands_on(varyings v) : SV_Target { return v.value; }

// the pixel shader traces, for the ray its vertex shader names
varyings vs_names(uint i : SV_VertexID)
{
    varyings const o = {pixel_of(first + i), first + i};
    return o;
}
uint ps_traces(varyings v) : SV_Target { return answer_of(v.value); }
