// SGL compute entry point 'looped', written as HLSL for dx12.
// Generated: the SGL source is what to edit.

static const int hit_decision_accept = 0;
static const int hit_decision_ignore = 1;
static const int hit_decision_accept_and_end_search = 2;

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
void looped(uint3 id_in : SV_DispatchThreadID)
{
    const int3 id = int3(id_in);
    const float a = float(id.x) * 0.1;
    const float3 d = normalize(float3(cos(a), sin(a), 0.5));
    float3 from = float3(0.0, 0.0, 0.0);
    bool hit = false;
    for (int layer = 0; layer < 4; ++layer)
    {
        const float3 origin = float3(from);
        const float3 direction = float3(d);
        ray r;
        r.origin = origin;
        r.direction = direction;
        r.t_min = 0.0;
        r.t_max = 3.0e+38;
        r.time = 0.0;
        RayQuery<RAY_FLAG_NONE> q;
        RayDesc ray_desc_1;
        ray_desc_1.Origin = r.origin;
        ray_desc_1.TMin = r.t_min;
        ray_desc_1.Direction = r.direction;
        ray_desc_1.TMax = r.t_max;
        q.TraceRayInline(probe_world, (uint(1536) & ~1024u), uint(3), ray_desc_1);
        while (q.Proceed())
        {
            if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
            {
                const float2 b = q.CandidateTriangleBarycentrics();
                const float3 barycentrics = float3(1.0 - b.x - b.y, b);
                int cluster_id;
                cluster_id = -1;
                int d_1;
                if (barycentrics.x > 0.25)
                {
                    d_1 = hit_decision_accept;
                }
                else
                {
                    d_1 = hit_decision_ignore;
                }
                if (d_1 != hit_decision_ignore)
                {
                    q.CommitNonOpaqueTriangleHit();
                }
                if (d_1 == hit_decision_accept_and_end_search)
                {
                    q.Abort();
                }
            }
        }
        triangle_hit h;
        if (int(q.CommittedStatus()) == 0)
        {
            const float4 zero = float4(0.0, 0.0, 0.0, 0.0);
            const float t_1 = r.t_max;
            const row_major float3x4 object_to_world_1 = float3x4(zero, zero, zero);
            triangle_hit triangle_hit_value;
            triangle_hit_value.is_hit = false;
            triangle_hit_value.t = t_1;
            triangle_hit_value.ray_ = r;
            triangle_hit_value.instance_id = 0;
            triangle_hit_value.instance_index = 0;
            triangle_hit_value.geometry_index = 0;
            triangle_hit_value.primitive_index = 0;
            triangle_hit_value.barycentrics = float3(0.0, 0.0, 0.0);
            triangle_hit_value.is_front_face = false;
            triangle_hit_value.object_to_world = object_to_world_1;
            triangle_hit_value.world_to_object = object_to_world_1;
            triangle_hit_value.cluster_id = -1;
            h = triangle_hit_value;
        }
        else
        {
            const float2 b_1 = q.CommittedTriangleBarycentrics();
            const float t_2 = q.CommittedRayT();
            const int instance_id_1 = int(q.CommittedInstanceID());
            const int instance_index_1 = int(q.CommittedInstanceIndex());
            const int geometry_index_1 = int(q.CommittedGeometryIndex());
            const int primitive_index_1 = int(q.CommittedPrimitiveIndex());
            const float3 barycentrics_1 = float3(1.0 - b_1.x - b_1.y, b_1);
            const bool is_front_face_1 = q.CommittedTriangleFrontFace();
            const float4 r0_2 = q.CommittedObjectToWorld3x4()[0];
            const float4 r1_2 = q.CommittedObjectToWorld3x4()[1];
            const float4 r2_2 = q.CommittedObjectToWorld3x4()[2];
            const row_major float3x4 object_to_world_2 = float3x4(r0_2, r1_2, r2_2);
            const float4 r0_3 = q.CommittedWorldToObject3x4()[0];
            const float4 r1_3 = q.CommittedWorldToObject3x4()[1];
            const float4 r2_3 = q.CommittedWorldToObject3x4()[2];
            const row_major float3x4 world_to_object_2 = float3x4(r0_3, r1_3, r2_3);
            int cluster_id_1;
            cluster_id_1 = -1;
            triangle_hit triangle_hit_value_1;
            triangle_hit_value_1.is_hit = true;
            triangle_hit_value_1.t = t_2;
            triangle_hit_value_1.ray_ = r;
            triangle_hit_value_1.instance_id = instance_id_1;
            triangle_hit_value_1.instance_index = instance_index_1;
            triangle_hit_value_1.geometry_index = geometry_index_1;
            triangle_hit_value_1.primitive_index = primitive_index_1;
            triangle_hit_value_1.barycentrics = barycentrics_1;
            triangle_hit_value_1.is_front_face = is_front_face_1;
            triangle_hit_value_1.object_to_world = object_to_world_2;
            triangle_hit_value_1.world_to_object = world_to_object_2;
            triangle_hit_value_1.cluster_id = cluster_id_1;
            h = triangle_hit_value_1;
        }
        hit = h.is_hit;
        if (!hit)
        {
            break;
        }
        from = from + d * (h.t + 0.001);
    }
    uint if_5_result;
    if (hit)
    {
        if_5_result = 1u;
    }
    else
    {
        if_5_result = 2u;
    }
    probe_values[id.x] = if_5_result;
}
