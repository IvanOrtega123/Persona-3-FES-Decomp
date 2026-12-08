// Local -> local copy (compute). Compiled at build time with fxc (CMakeLists.txt).
RWByteAddressBuffer mem : register(u0);
#include "gs_common.hlsli"
cbuffer Copy : register(b0) { uint spsm, sbp, sbw, sx, sy, dpsm, dbp, dbw, dx, dy, w, count, stride, scatter, p0, p1; };
RWStructuredBuffer<uint> tmp : register(u1);
[numthreads(256, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint i = id.y * stride + id.x;
    if (i >= count) return;
    uint x = i % w, y = i / w;
    if (scatter == 0) tmp[i] = readPixel(spsm, sbp, sbw, sx + x, sy + y);
    else writePixel(dpsm, dbp, dbw, dx + x, dy + y, tmp[i]);
}
