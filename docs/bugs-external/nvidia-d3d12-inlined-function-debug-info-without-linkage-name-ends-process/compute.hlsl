RWStructuredBuffer<float> output : register(u0);

float scale(float x)
{
    return x * 3.0f;
}

[numthreads(64, 1, 1)]
void cs(uint i : SV_DispatchThreadID)
{
    output[i] = scale(output[i]);
}
