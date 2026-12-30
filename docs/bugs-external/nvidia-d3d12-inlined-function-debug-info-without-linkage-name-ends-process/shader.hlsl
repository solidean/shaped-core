RWStructuredBuffer<float> output : register(u0);

float scale(float x)
{
    return x * 3.0f;
}

[shader("raygeneration")]
void raygen()
{
    uint i = DispatchRaysIndex().x;
    output[i] = scale(output[i]);
}
