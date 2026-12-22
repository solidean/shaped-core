// SGL compute entry point 'layered', written as HLSL for dx12.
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
void layered(uint3 id_in : SV_DispatchThreadID)
{
    const int3 id = int3(id_in);
    const float a = float(id.x) * 0.1;
    const float3 d = normalize(float3(cos(a), sin(a), 0.5));
    float3 from = float3(0.0, 0.0, 0.0);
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
    for (int layer = 0; layer < 4; ++layer)
    {
        if (!h.is_hit)
        {
            break;
        }
        from = from + d * (h.t + 0.001);
        const float3 origin_3 = float3(from);
        ray r_1;
        r_1.origin = origin_3;
        r_1.direction = direction;
        r_1.t_min = 0.0;
        r_1.t_max = 3.0e+38;
        r_1.time = 0.0;
        RayQuery<RAY_FLAG_NONE> q_1;
        RayDesc ray_desc_2;
        ray_desc_2.Origin = r_1.origin;
        ray_desc_2.TMin = r_1.t_min;
        ray_desc_2.Direction = r_1.direction;
        ray_desc_2.TMax = r_1.t_max;
        q_1.TraceRayInline(probe_world, (uint(1536) & ~1024u), uint(3), ray_desc_2);
        while (q_1.Proceed())
        {
            if (q_1.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
            {
                const float2 b_6 = q_1.CandidateTriangleBarycentrics();
                const float3 barycentrics_4 = float3(1.0 - b_6.x - b_6.y, b_6);
                int cluster_id_2;
                cluster_id_2 = -1;
                int d_3;
                if (barycentrics_4.x > 0.25)
                {
                    d_3 = hit_decision_accept;
                }
                else
                {
                    d_3 = hit_decision_ignore;
                }
                if (d_3 != hit_decision_ignore)
                {
                    q_1.CommitNonOpaqueTriangleHit();
                }
                if (d_3 == hit_decision_accept_and_end_search)
                {
                    q_1.Abort();
                }
            }
        }
        triangle_hit committed_of_1_result;
        if (int(q_1.CommittedStatus()) == 0)
        {
            const float4 zero_2 = float4(0.0, 0.0, 0.0, 0.0);
            const float t_9 = r_1.t_max;
            const row_major float3x4 object_to_world_7 = float3x4(zero_2, zero_2, zero_2);
            triangle_hit triangle_hit_value_2;
            triangle_hit_value_2.is_hit = false;
            triangle_hit_value_2.t = t_9;
            triangle_hit_value_2.ray_ = r_1;
            triangle_hit_value_2.instance_id = 0;
            triangle_hit_value_2.instance_index = 0;
            triangle_hit_value_2.geometry_index = 0;
            triangle_hit_value_2.primitive_index = 0;
            triangle_hit_value_2.barycentrics = float3(0.0, 0.0, 0.0);
            triangle_hit_value_2.is_front_face = false;
            triangle_hit_value_2.object_to_world = object_to_world_7;
            triangle_hit_value_2.world_to_object = object_to_world_7;
            triangle_hit_value_2.cluster_id = -1;
            committed_of_1_result = triangle_hit_value_2;
        }
        else
        {
            const float2 b_7 = q_1.CommittedTriangleBarycentrics();
            const float t_10 = q_1.CommittedRayT();
            const int instance_id_5 = int(q_1.CommittedInstanceID());
            const int instance_index_5 = int(q_1.CommittedInstanceIndex());
            const int geometry_index_5 = int(q_1.CommittedGeometryIndex());
            const int primitive_index_5 = int(q_1.CommittedPrimitiveIndex());
            const float3 barycentrics_5 = float3(1.0 - b_7.x - b_7.y, b_7);
            const bool is_front_face_4 = q_1.CommittedTriangleFrontFace();
            const float4 r0_10 = q_1.CommittedObjectToWorld3x4()[0];
            const float4 r1_10 = q_1.CommittedObjectToWorld3x4()[1];
            const float4 r2_10 = q_1.CommittedObjectToWorld3x4()[2];
            const row_major float3x4 object_to_world_8 = float3x4(r0_10, r1_10, r2_10);
            const float4 r0_11 = q_1.CommittedWorldToObject3x4()[0];
            const float4 r1_11 = q_1.CommittedWorldToObject3x4()[1];
            const float4 r2_11 = q_1.CommittedWorldToObject3x4()[2];
            const row_major float3x4 world_to_object_8 = float3x4(r0_11, r1_11, r2_11);
            int cluster_id_3;
            cluster_id_3 = -1;
            triangle_hit triangle_hit_value_3;
            triangle_hit_value_3.is_hit = true;
            triangle_hit_value_3.t = t_10;
            triangle_hit_value_3.ray_ = r_1;
            triangle_hit_value_3.instance_id = instance_id_5;
            triangle_hit_value_3.instance_index = instance_index_5;
            triangle_hit_value_3.geometry_index = geometry_index_5;
            triangle_hit_value_3.primitive_index = primitive_index_5;
            triangle_hit_value_3.barycentrics = barycentrics_5;
            triangle_hit_value_3.is_front_face = is_front_face_4;
            triangle_hit_value_3.object_to_world = object_to_world_8;
            triangle_hit_value_3.world_to_object = world_to_object_8;
            triangle_hit_value_3.cluster_id = cluster_id_3;
            committed_of_1_result = triangle_hit_value_3;
        }
        h = committed_of_1_result;
    }
    uint if_10_result;
    if (h.is_hit)
    {
        if_10_result = 1u;
    }
    else
    {
        if_10_result = 2u;
    }
    probe_values[id.x] = if_10_result;
}
