// Host -> local transfer (compute). Compiled at build time with fxc (CMakeLists.txt).
RWByteAddressBuffer mem : register(u0);
#include "gs_common.hlsli"
cbuffer Xfer : register(b0) { uint psm, bp, bw, x0, y0, w, first, count, stride, p0, p1, p2; };
StructuredBuffer<uint> pixels : register(t0);
[numthreads(256, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint i = id.y * stride + id.x;
    if (i >= count) return;
    uint n = first + i;
    writePixel(psm, bp, bw, x0 + n % w, y0 + n / w, pixels[i]);
}
