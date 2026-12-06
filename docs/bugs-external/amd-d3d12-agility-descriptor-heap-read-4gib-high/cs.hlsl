
ByteAddressBuffer src : register(t0);
RWByteAddressBuffer dst : register(u0);
[numthreads(64, 1, 1)]
void main(uint i : SV_DispatchThreadID) { dst.Store(i * 4, src.Load(i * 4) + 1); }
