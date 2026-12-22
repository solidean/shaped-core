// SGL compute entry point 'opaque', written as HLSL for dx12.
// Generated: the SGL source is what to edit.

struct ray
{
    float3 origin;
    float3 direction;
    float t_min;
    float t_max;
    float time;
};

struct triangle_hit
{
    bool is_hit;
    float t;
    ray ray_;
    int instance_id;
    int instance_index;
    int geometry_index;
    int primitive_index;
    float3 barycentrics;
    bool is_front_face;
    row_major float3x4 object_to_world;
    row_major float3x4 world_to_object;
    int cluster_id;
};

RaytracingAccelerationStructure probe_world : register(t0, space0);
RWStructuredBuffer<uint> probe_values : register(u1, space0);

[numthreads(64, 1, 1)]
void opaque(uint3 id_in : SV_DispatchThreadID)
{
    const int3 id = int3(id_in);
    const float a = float(id.x) * 0.1;
    const float3 d = normalize(float3(cos(a), sin(a), 0.5));
    const float3 direction = float3(d);
    ray r;
    r.origin = float3(0.0, 0.0, 0.0);
    r.direction = direction;
    r.t_min = 0.0;
    r.t_max = 3.0e+38;
    r.time = 0.0;
    RayQuery<RAY_FLAG_FORCE_OPAQUE> q;
    RayDesc ray_desc_1;
    ray_desc_1.Origin = r.origin;
    ray_desc_1.TMin = r.t_min;
    ray_desc_1.Direction = r.direction;
    ray_desc_1.TMax = r.t_max;
    q.TraceRayInline(probe_world, (uint(513) & ~1024u), uint(255), ray_desc_1);
    while (q.Proceed())
    {
        continue;
    }
    triangle_hit h;
    if (int(q.CommittedStatus()) == 0)
    {
        const float4 zero = float4(0.0, 0.0, 0.0, 0.0);
        const float t = r.t_max;
        const row_major float3x4 object_to_world = float3x4(zero, zero, zero);
        triangle_hit triangle_hit_value;
        triangle_hit_value.is_hit = false;
        triangle_hit_value.t = t;
        triangle_hit_value.ray_ = r;
        triangle_hit_value.instance_id = 0;
        triangle_hit_value.instance_index = 0;
        triangle_hit_value.geometry_index = 0;
        triangle_hit_value.primitive_index = 0;
        triangle_hit_value.barycentrics = float3(0.0, 0.0, 0.0);
        triangle_hit_value.is_front_face = false;
        triangle_hit_value.object_to_world = object_to_world;
        triangle_hit_value.world_to_object = object_to_world;
        triangle_hit_value.cluster_id = -1;
        h = triangle_hit_value;
    }
    else
    {
        const float2 b = q.CommittedTriangleBarycentrics();
        const float t_1 = q.CommittedRayT();
        const int instance_id = int(q.CommittedInstanceID());
        const int instance_index = int(q.CommittedInstanceIndex());
        const int geometry_index = int(q.CommittedGeometryIndex());
        const int primitive_index = int(q.CommittedPrimitiveIndex());
        const float3 barycentrics = float3(1.0 - b.x - b.y, b);
        const bool is_front_face = q.CommittedTriangleFrontFace();
        const float4 r0 = q.CommittedObjectToWorld3x4()[0];
        const float4 r1 = q.CommittedObjectToWorld3x4()[1];
        const float4 r2 = q.CommittedObjectToWorld3x4()[2];
        const row_major float3x4 object_to_world_1 = float3x4(r0, r1, r2);
        const float4 r0_1 = q.CommittedWorldToObject3x4()[0];
        const float4 r1_1 = q.CommittedWorldToObject3x4()[1];
        const float4 r2_1 = q.CommittedWorldToObject3x4()[2];
        const row_major float3x4 world_to_object_1 = float3x4(r0_1, r1_1, r2_1);
        int cluster_id;
        cluster_id = -1;
        triangle_hit triangle_hit_value_1;
        triangle_hit_value_1.is_hit = true;
        triangle_hit_value_1.t = t_1;
        triangle_hit_value_1.ray_ = r;
        triangle_hit_value_1.instance_id = instance_id;
        triangle_hit_value_1.instance_index = instance_index;
        triangle_hit_value_1.geometry_index = geometry_index;
        triangle_hit_value_1.primitive_index = primitive_index;
        triangle_hit_value_1.barycentrics = barycentrics;
        triangle_hit_value_1.is_front_face = is_front_face;
        triangle_hit_value_1.object_to_world = object_to_world_1;
        triangle_hit_value_1.world_to_object = world_to_object_1;
        triangle_hit_value_1.cluster_id = cluster_id;
        h = triangle_hit_value_1;
    }
    uint if_3_result;
    if (h.is_hit)
    {
        if_3_result = 1u;
    }
    else
    {
        if_3_result = 2u;
    }
    probe_values[id.x] = if_3_result;
}
