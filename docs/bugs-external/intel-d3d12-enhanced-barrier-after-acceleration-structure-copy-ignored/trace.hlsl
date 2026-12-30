// One ray per lane along +z through y = 1, at x = 0.25 + 0.5 * lane; each lane stores the committed hit's t, or 0 on a miss.

RaytracingAccelerationStructure world : register(t0);
RWStructuredBuffer<float> ts : register(u1);

[numthreads(16, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    RayDesc ray;
    ray.Origin = float3(0.25 + 0.5 * float(id.x), 1.0, -1.0);
    ray.Direction = float3(0.0, 0.0, 1.0);
    ray.TMin = 0.0;
    ray.TMax = 100.0;

    RayQuery<RAY_FLAG_FORCE_OPAQUE> q;
    q.TraceRayInline(world, RAY_FLAG_NONE, 0xff, ray);
    q.Proceed();
    ts[id.x] = q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? q.CommittedRayT() : 0.0;
}
