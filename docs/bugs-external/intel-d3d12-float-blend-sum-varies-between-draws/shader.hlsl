// Quads that overlap, drawn in one draw call and summed by a One + One blend.
// Each quad's colour is constant over it, so the pixel shader does nothing but pass it on;
// what is summed at a pixel, and in which order, is fixed by the quads' order in the draw.

struct Varyings
{
    float4 position : SV_Position;
    nointerpolation float4 colour : COLOR;
};

static const float2 kCorners[6] = {
    float2(-1, -1), float2(1, -1), float2(1, 1),
    float2(-1, -1), float2(1, 1), float2(-1, 1),
};

uint hash(uint x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

float unit(uint h)
{
    return float(h & 0xffffu) / 65535.0;
}

// The first quad's index: 0 for one draw of every quad, the quad's own for a draw of one quad
// (SV_VertexID does not count the draw's start vertex).
cbuffer Draw : register(b0)
{
    uint firstQuad;
};

// Six vertices a quad, placed and coloured by its index alone.
Varyings vs(uint vertex : SV_VertexID)
{
    const uint quad = firstQuad + vertex / 6;
    const uint h = hash(quad + 1);
    const float2 centre = float2(unit(hash(h)), unit(hash(h + 1))) * 1.2 - 0.6;
    const float radius = 0.1 + 0.3 * unit(hash(h + 2));
    Varyings v;
    v.position = float4(centre + radius * kCorners[vertex % 6], 0.5, 1.0);
    v.colour = float4(unit(hash(h + 3)), unit(hash(h + 4)), unit(hash(h + 5)), unit(hash(h + 6))) * 3.0;
#ifdef EXACT_VALUES
    // whole numbers 0 to 3, whose sums a half holds exactly in any order
    v.colour = floor(v.colour);
#endif
    // otherwise values with bits below a half's precision once summed, so the order of the sum shows
    return v;
}

float4 ps(Varyings v) : SV_Target
{
    return v.colour;
}
