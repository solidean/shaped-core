// One ray per lane of an 8x8 group, straight along +z from z = -1, through x in [0, 8) and y in [0, 4).
// A lane stores 1 + the InstanceID of the instance its ray met, and 0 where it met none.

RaytracingAccelerationStructure world : register(t0);
RWStructuredBuffer<uint> values : register(u1);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    RayDesc ray;
    ray.Origin = float3(id.x + 0.25, (id.y + 0.5) * 0.5, -1.0);
    ray.Direction = float3(0, 0, 1);
    ray.TMin = 0.0;
    ray.TMax = 100.0;

    RayQuery<RAY_FLAG_FORCE_OPAQUE> q;
    q.TraceRayInline(world, RAY_FLAG_NONE, 0xFF, ray);
    q.Proceed();

    values[id.y * 8 + id.x] = q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 1 + q.CommittedInstanceID() : 0;
}
