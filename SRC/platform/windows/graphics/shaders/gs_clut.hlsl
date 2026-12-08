// CLUT load (compute). Compiled at build time with fxc (CMakeLists.txt).
RWByteAddressBuffer mem : register(u0);
#include "gs_common.hlsli"
cbuffer Clut : register(b0) { uint cpsm, cbp, t8, csa; };
[numthreads(256, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x;
    if (i >= (t8 ? 256u : 16u)) return;
    uint x, y;
    if (t8) { x = (i & 7) | ((i & 0x10) ? 8 : 0); y = ((i >> 5) << 1) | ((i & 8) ? 1 : 0); }
    else { x = i & 7; y = i >> 3; }
    uint slot = t8 ? i : ((csa * 16 + i) & 511);
    mem.Store(CLUT_BASE + slot * 4, readPixel(cpsm, cbp, 1, x, y));
}
