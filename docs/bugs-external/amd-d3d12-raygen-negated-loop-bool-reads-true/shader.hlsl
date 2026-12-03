// shader.sgl as HLSL, for reading, and the source of dxc.dxil: `dxc -T lib_6_6 -O3 shader.hlsl -Fo dxc.dxil`.
// DXC folds the `!reachable` below into the select that reads it, swapping its two values,
// so the container it writes holds no `xor reachable, true` and runs right: HLSL through DXC cannot reach the defect.
// rg-xor.dxil is this program as a producer that keeps the `not` writes it.

struct probe
{
    float t;
    uint reachable;
};

struct shadow
{
    int lit;
};

RaytracingAccelerationStructure world : register(t0);
RWStructuredBuffer<int> values : register(u1);

[shader("miss")]
void ms(inout probe p)
{
    p.t = -1.0;
}

// The hit traces a ray of its own (ray type 1), which misses and whose result nothing reads; without it the raygen runs right.
[shader("closesthit")]
void ch(inout probe p, in BuiltInTriangleIntersectionAttributes attributes)
{
    shadow s;
    s.lit = 0;
    RayDesc r;
    r.Origin = float3(0.0, 0.0, -5.0);
    r.TMin = 0.0;
    r.Direction = float3(0.0, 0.0, -1.0);
    r.TMax = 1.0;
    TraceRay(world, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER, 0xff, 1, 2, 1, r, s);
    p.t = RayTCurrent();
    p.reachable = 1u;
}

// Each lane's ray hits the triangle, whose hit says the next segment is reachable, and the ray back escapes.
// So the escape reads `reachable` as true and stores 50; 100 is the weight of an unreachable segment.
[shader("raygeneration")]
void rg()
{
    const int x = int(DispatchRaysIndex().x);
    float w = 0.0;
    float3 origin = float3(float(x), 0.5, -1.0);
    float3 dir = float3(0.0, 0.0, 1.0);
    bool reachable = true;
    for (int b = 0; b <= 2; ++b)
    {
        probe p;
        p.t = 0.0;
        p.reachable = 0u;
        RayDesc r;
        r.Origin = origin;
        r.TMin = 0.0;
        r.Direction = dir;
        r.TMax = 10000.0;
        TraceRay(world, RAY_FLAG_NONE, 0xff, 0, 2, 0, r, p);
        if (p.t < 0.0)
        {
            w = !reachable ? 1.0 : 0.5;
            break;
        }
        reachable = p.reachable != 0u;
        origin = origin + dir * (p.t - 0.01);
        dir = -dir;
    }
    values[x] = int(w * 100.0);
}
