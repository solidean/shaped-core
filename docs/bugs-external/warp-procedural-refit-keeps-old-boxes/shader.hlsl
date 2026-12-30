// One ray per lane of an 8x8 group, straight along +z through the square [0, 4) x [0, 4) at z = -1.
// Every procedural candidate is committed at t = 1, so a lane stores 1 + the primitive index of whichever box its ray
// met, and 0 where it met none.

RaytracingAccelerationStructure world : register(t0);
RWStructuredBuffer<uint> values : register(u1);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    RayDesc ray;
    ray.Origin = float3((id.x + 0.5) * 0.5, (id.y + 0.5) * 0.5, -1.0);
    ray.Direction = float3(0, 0, 1);
    ray.TMin = 0.0;
    ray.TMax = 100.0;

    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(world, RAY_FLAG_NONE, 0xFF, ray);
    while (q.Proceed())
        if (q.CandidateType() == CANDIDATE_PROCEDURAL_PRIMITIVE)
            q.CommitProceduralPrimitiveHit(1.0);

    values[id.y * 8 + id.x] = q.CommittedStatus() == COMMITTED_PROCEDURAL_PRIMITIVE_HIT ? 1 + q.CommittedPrimitiveIndex() : 0;
}
