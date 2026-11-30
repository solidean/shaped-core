// A ray generation shader: an inline ray query's candidate loop, then a TraceRay.
//
// Every ray starts at z = 0, heads +z and crosses the scene's single non-opaque quad at z = 1 once, so the loop
// sees exactly one candidate: the expected output per ray is float4(1, 1.0, 2.0, 0) - one candidate, the nearest
// candidate's t 1.0, the miss shader's payload 2.0 (the traced ray's interval [3, 4] lies behind the quad).
//
// Compiled as is, the nearest t comes out 0 on the affected driver; the candidate count is right.
// Variants (each one change, each correct on the same driver):
//   -DNO_SKIP_PROCEDURAL  RAY_FLAG_NONE in place of RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES in the query's flags
//   -DSKIP_IN_TRACE       the skip in TraceRayInline's run-time flags, none in the query's (SGL's workaround)
//   -DNO_TRACERAY         no TraceRay after the loop
//   -DCOMMITTED           the loop commits each candidate; the nearest t is read after the loop (CommittedRayT)
RaytracingAccelerationStructure scene : register(t0);
RWStructuredBuffer<float4> output : register(u0);

struct Payload
{
    float value;
};

[shader("miss")]
void miss(inout Payload p)
{
    p.value = 2.0;
}

#if defined(NO_SKIP_PROCEDURAL)
#define QUERY_FLAGS RAY_FLAG_NONE
#define TRACE_FLAGS RAY_FLAG_NONE
#elif defined(SKIP_IN_TRACE)
#define QUERY_FLAGS RAY_FLAG_NONE
#define TRACE_FLAGS RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES
#else
#define QUERY_FLAGS RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES
#define TRACE_FLAGS RAY_FLAG_NONE
#endif

[shader("raygeneration")]
void raygen()
{
    const uint2 id = DispatchRaysIndex().xy;
    RayDesc ray;
    ray.Origin = float3((id.x + 0.5) / 64.0, (id.y + 0.5) / 64.0, 0.0);
    ray.Direction = float3(0.0, 0.0, 1.0);
    ray.TMin = 0.5;
    ray.TMax = 2.0;

    RayQuery<QUERY_FLAGS> q;
    q.TraceRayInline(scene, TRACE_FLAGS, 0xff, ray);
    uint n = 0;
    float nearestT = 1.0e30;
    while (q.Proceed())
    {
#ifdef COMMITTED
        q.CommitNonOpaqueTriangleHit();
#else
        nearestT = min(nearestT, q.CandidateTriangleRayT());
#endif
        ++n;
    }
#ifdef COMMITTED
    nearestT = q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? q.CommittedRayT() : 1.0e30;
#endif

    float traced = 0.0;
#ifndef NO_TRACERAY
    Payload p;
    p.value = 0.0;
    ray.TMin = 3.0;
    ray.TMax = 4.0;
    TraceRay(scene, RAY_FLAG_NONE, 0xff, 0, 0, 0, ray, p);
    traced = p.value;
#endif
    output[id.y * 64 + id.x] = float4(float(n), nearestT, traced, 0.0);
}
