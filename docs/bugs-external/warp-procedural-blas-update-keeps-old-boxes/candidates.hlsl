// One ray per lane along +z through y = 1, at x = 0.25 + 0.5 * lane, over a BLAS of boxes placed by repro.cc.
// Each lane stores a bit per primitive whose box became a procedural candidate, committing none, so every box the ray enters is visited.
//
//     dxc -T cs_6_5 -E main candidates.hlsl -Fo candidates.dxil

RaytracingAccelerationStructure world : register(t0);
RWStructuredBuffer<uint> masks : register(u1);

[numthreads(16, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    RayDesc ray;
    ray.Origin = float3(0.25 + 0.5 * float(id.x), 1.0, -1.0);
    ray.Direction = float3(0.0, 0.0, 1.0);
    ray.TMin = 0.0;
    ray.TMax = 100.0;

    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(world, RAY_FLAG_NONE, 0xff, ray);
    uint mask = 0;
    while (q.Proceed())
    {
        if (q.CandidateType() == CANDIDATE_PROCEDURAL_PRIMITIVE)
            mask |= 1u << q.CandidatePrimitiveIndex();
    }
    masks[id.x] = mask;
}
