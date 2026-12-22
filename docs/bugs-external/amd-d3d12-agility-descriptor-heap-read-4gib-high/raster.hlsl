// A full-screen triangle whose pixels are src[7], read through the descriptor table at t0.
ByteAddressBuffer src : register(t0);

float4 vs(uint id : SV_VertexID) : SV_Position
{
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * 2 - 1, 0, 1);
}

float ps() : SV_Target
{
    return float(src.Load(7 * 4));
}
