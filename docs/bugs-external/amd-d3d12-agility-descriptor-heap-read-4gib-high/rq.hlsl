// 64 rays straight down +z through the one triangle, each storing 1 where it hit, read through the table at t0 and u0.
RaytracingAccelerationStructure scene : register(t0);
RWByteAddressBuffer hits : register(u0);

[numthreads(64, 1, 1)]
void main(uint i : SV_DispatchThreadID)
{
    RayDesc ray;
    ray.Origin = float3((float(i) + 0.5) / 64 - 0.5, -0.25, -1);
    ray.Direction = float3(0, 0, 1);
    ray.TMin = 0;
    ray.TMax = 10;
    RayQuery<RAY_FLAG_FORCE_OPAQUE> q;
    q.TraceRayInline(scene, RAY_FLAG_NONE, 0xFF, ray);
    q.Proceed();
    hits.Store(i * 4, q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 1u : 0u);
}
