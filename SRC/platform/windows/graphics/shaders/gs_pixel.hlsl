// GS pixel shader (gs_raster.cpp's drawFragment). Compiled at build time with fxc in four
// variants (CMakeLists.txt): USE_ROV picks the rasterizer-ordered view, USE_DOUBLE exact division.
#ifdef USE_ROV
RasterizerOrderedByteAddressBuffer mem : register(u0);
#else
RWByteAddressBuffer mem : register(u0);
#endif
#include "gs_common.hlsli"
cbuffer Draw : register(b0) {
    uint fpsm, fbp, fbw, zpsm;
    uint zbp, zmsk, tme, fst;
    uint abe, tpsm, tbp, tbw;
    int tw, th; uint tcc, tfx;
    uint cpsm32, csa, lcm, mmag;
    uint mmin, lodL; float lodK; uint wms;
    uint wmt; int minu, maxu, minv;
    int maxv; uint aem, ta0, ta1;
    uint ate, atst; int aref; uint afail;
    uint date, datm, zte, ztst;
    uint ba, bb, bc, bd;
    uint fix, fba, pabe, colclamp;
    uint fbmsk; int sx0, sx1, sy0;
    int sy1; uint zmax, tri, iip;
};
// One record per Direct3D triangle (10 float4): its GS triangle (kind 0) or sprite (kind 1, v0 =
// first and v1 = second vertex), vertex k in [3k, 3k + 2] as (x, y, z bits, r) (g, b, a, s)
// (t, q, u, v), kind in [9].x.
StructuredBuffer<float4> recs : register(t0);
struct GV { float x, y; uint z; float r, g, b, a, s, t, q, u, v; };
GV loadV(uint base, uint k)
{
    float4 p0 = recs[base + 3 * k], p1 = recs[base + 3 * k + 1], p2 = recs[base + 3 * k + 2];
    GV o;
    o.x = p0.x; o.y = p0.y; o.z = asuint(p0.z); o.r = p0.w;
    o.g = p1.x; o.b = p1.y; o.a = p1.z; o.s = p1.w;
    o.t = p2.x; o.q = p2.y; o.u = p2.z; o.v = p2.w;
    return o;
}
// Correctly rounded division where the device has double division; GPU float division may be
// off by an ulp or two, which moves texel and edge decisions away from gs_raster.cpp's.
float fdiv(float n, float d)
{
#ifdef USE_DOUBLE
    return (float)((double)n / (double)d);
#else
    return n / d;
#endif
}
float edgeW(GV a, GV b, float px, float py, float area)
{
    precise float n = (b.x - a.x) * (py - a.y) - (b.y - a.y) * (px - a.x);
    return fdiv(n, area);
}
bool owns(GV a, GV b, float e, float area)
{
    if (e > 0) return true;
    if (e < 0) return false;
    precise float sg = area > 0 ? 1.0 : -1.0;
    precise float ex = (b.x - a.x) * sg, ey = (b.y - a.y) * sg;
    return ey < 0 || (ey == 0 && ex > 0);
}
struct PsIn {
    float4 pos : SV_Position;
    noperspective float zf : ZF;
    nointerpolation uint zc : ZC;
    nointerpolation uint flags : FLAGS;
    noperspective float4 col : COLOR;
    nointerpolation float4 fcol : FCOLOR;
    noperspective float3 stq : STQ;
    noperspective float2 uv : UV;
    uint prim : SV_PrimitiveID;
};
uint expand16(uint c, bool isTex)
{
    uint r = (c & 0x1F) << 3, g = ((c >> 5) & 0x1F) << 3, b = ((c >> 10) & 0x1F) << 3, a;
    if (!isTex) a = (c & 0x8000) ? 0x80 : 0;
    else if (aem != 0 && (c & 0x7FFF) == 0 && (c & 0x8000) == 0) a = 0;
    else a = (c & 0x8000) ? ta1 : ta0;
    return r | (g << 8) | (b << 16) | (a << 24);
}
int wrapc(int c, uint mode, int size, int mn, int mx)
{
    if (mode == 0) return c & (size - 1);
    if (mode == 1) return clamp(c, 0, size - 1);
    if (mode == 2) return clamp(c, mn, mx);
    return (c & mn) | mx;
}
uint sampleTexture(int u, int v)
{
    u = wrapc(u, wms, tw, minu, maxu);
    v = wrapc(v, wmt, th, minv, maxv);
    uint raw = readPixel(tpsm, tbp, tbw, (uint)u, (uint)v);
    if (tpsm == 0x00) return raw;
    if (tpsm == 0x01) return raw | (((aem != 0 && raw == 0) ? 0u : ta0) << 24);
    if (tpsm == 0x02 || tpsm == 0x0A) return expand16(raw, true);
    bool t8 = tpsm == 0x13 || tpsm == 0x1B;
    uint entry = mem.Load(CLUT_BASE + (t8 ? raw : ((csa * 16 + raw) & 511)) * 4);
    return cpsm32 != 0 ? entry : expand16(entry, true);
}
void main(PsIn i)
{
    int x = (int)i.pos.x, y = (int)i.pos.y;
    if (x < sx0 || x > sx1 || y < sy0 || y > sy1) return;
    int r, g, b, a;
    uint z;
    precise float S, T, Q, U, V;
    if (tri != 0) {
        // gs_raster.cpp's rasterise(), per pixel, in the same order of float operations.
        uint base = i.prim * 10;
        GV v0 = loadV(base, 0), v1 = loadV(base, 1), v2 = loadV(base, 2);
        precise float px = (float)x, py = (float)y;
        if (asuint(recs[base + 9].x) == 1) {
            precise float dx = v1.x - v0.x, dy = v1.y - v0.y;
            precise float tx = dx != 0 ? fdiv(px - v0.x, dx) : 0.0;
            precise float ty = dy != 0 ? fdiv(py - v0.y, dy) : 0.0;
            r = (int)v1.r; g = (int)v1.g; b = (int)v1.b; a = (int)v1.a;
            z = v1.z;
            U = v0.u + (v1.u - v0.u) * tx;
            V = v0.v + (v1.v - v0.v) * ty;
            S = v0.s + (v1.s - v0.s) * tx;
            T = v0.t + (v1.t - v0.t) * ty;
            Q = v1.q;
        } else {
            precise float area = (v1.x - v0.x) * (v2.y - v0.y) - (v2.x - v0.x) * (v1.y - v0.y);
            if (area == 0) return;
            precise float w0 = edgeW(v1, v2, px, py, area), w1 = edgeW(v2, v0, px, py, area), w2 = edgeW(v0, v1, px, py, area);
            if (!owns(v1, v2, w0, area) || !owns(v2, v0, w1, area) || !owns(v0, v1, w2, area)) return;
            if (iip != 0) {
                precise float fr = w0 * v0.r + w1 * v1.r + w2 * v2.r, fg = w0 * v0.g + w1 * v1.g + w2 * v2.g;
                precise float fb = w0 * v0.b + w1 * v1.b + w2 * v2.b, fa = w0 * v0.a + w1 * v1.a + w2 * v2.a;
                r = (int)fr; g = (int)fg; b = (int)fb; a = (int)fa;
            } else {
                r = (int)v2.r; g = (int)v2.g; b = (int)v2.b; a = (int)v2.a;
            }
#ifdef USE_DOUBLE
            precise double zd = (double)w0 * (double)v0.z + (double)w1 * (double)v1.z + (double)w2 * (double)v2.z;
            z = (uint)min(max(zd, 0.0), 4294967295.0);
#else
            precise float zf = w0 * (float)v0.z + w1 * (float)v1.z + w2 * (float)v2.z;
            z = (uint)clamp(zf, 0.0, 4294967040.0);
#endif
            S = w0 * v0.s + w1 * v1.s + w2 * v2.s;
            T = w0 * v0.t + w1 * v1.t + w2 * v2.t;
            Q = w0 * v0.q + w1 * v1.q + w2 * v2.q;
            U = w0 * v0.u + w1 * v1.u + w2 * v2.u;
            V = w0 * v0.v + w1 * v1.v + w2 * v2.v;
        }
    } else {
        // Points (and stepped lines): every value is the vertex's own.
        r = (int)i.fcol.r; g = (int)i.fcol.g; b = (int)i.fcol.b; a = (int)i.fcol.a;
        z = i.zc;
        S = i.stq.x; T = i.stq.y; Q = i.stq.z; U = i.uv.x; V = i.uv.y;
    }

    if (tme != 0) {
        precise float fu, fv, q = 1.0;
        if (fst != 0) {
            fu = U;
            fv = V;
        } else {
            q = Q != 0.0 ? Q : 1.0;
            fu = fdiv(S, q) * (float)tw;
            fv = fdiv(T, q) * (float)th;
        }
        float lod = lodK;
        if (lcm == 0 && fst == 0) lod = log2(1.0 / abs(q)) * (float)(1u << lodL) + lodK;
        bool bilinear = lod <= 0.0 ? mmag != 0 : (mmin == 1 || mmin == 3 || mmin == 5);
        uint t;
        if (!bilinear) {
            t = sampleTexture((int)floor(fu), (int)floor(fv));
        } else {
            int U = (int)floor(fu * 16.0) - 8, V = (int)floor(fv * 16.0) - 8;
            int u0 = U >> 4, v0 = V >> 4, wu = U & 15, wv = V & 15;
            uint c00 = sampleTexture(u0, v0), c10 = sampleTexture(u0 + 1, v0);
            uint c01 = sampleTexture(u0, v0 + 1), c11 = sampleTexture(u0 + 1, v0 + 1);
            t = 0;
            [unroll] for (uint sh = 0; sh < 32; sh += 8) {
                int top = (int)((c00 >> sh) & 255) * (16 - wu) + (int)((c10 >> sh) & 255) * wu;
                int bot = (int)((c01 >> sh) & 255) * (16 - wu) + (int)((c11 >> sh) & 255) * wu;
                t |= (uint)((top * (16 - wv) + bot * wv) >> 8) << sh;
            }
        }
        int tr = (int)(t & 255), tg = (int)((t >> 8) & 255), tb = (int)((t >> 16) & 255), ta = (int)(t >> 24);
        if (tfx == 0) {
            r = min(255, (tr * r) >> 7); g = min(255, (tg * g) >> 7); b = min(255, (tb * b) >> 7);
            if (tcc != 0) a = min(255, (ta * a) >> 7);
        } else if (tfx == 1) {
            r = tr; g = tg; b = tb;
            if (tcc != 0) a = ta;
        } else if (tfx == 2) {
            r = min(255, ((tr * r) >> 7) + a); g = min(255, ((tg * g) >> 7) + a); b = min(255, ((tb * b) >> 7) + a);
            if (tcc != 0) a = min(255, ta + a);
        } else {
            r = min(255, ((tr * r) >> 7) + a); g = min(255, ((tg * g) >> 7) + a); b = min(255, ((tb * b) >> 7) + a);
            if (tcc != 0) a = ta;
        }
    }

    bool writeFb = true, writeZ = zmsk == 0, writeAlpha = true;
    if (ate != 0) {
        bool ok = true;
        if (atst == 0) ok = false;
        else if (atst == 1) ok = true;
        else if (atst == 2) ok = a < aref;
        else if (atst == 3) ok = a <= aref;
        else if (atst == 4) ok = a == aref;
        else if (atst == 5) ok = a >= aref;
        else if (atst == 6) ok = a > aref;
        else ok = a != aref;
        if (!ok) {
            if (afail == 0) return;
            if (afail == 1) writeZ = false;
            else if (afail == 2) writeFb = false;
            else { writeZ = false; writeAlpha = false; }
        }
    }
    uint old = readPixel(fpsm, fbp, fbw, (uint)x, (uint)y);
    uint dst;
    if (fpsm == 0x00) dst = old;
    else if (fpsm == 0x01 || fpsm == 0x31 || fpsm == 0x30) dst = (old & 0xFFFFFF) | 0x80000000;
    else dst = expand16(old, false);
    if (date != 0 && ((dst >> 31) & 1) != datm) return;
    if (zte != 0) {
        uint zz = min(z, zmax);
        uint oldZ = readPixel(zpsm, zbp, fbw, (uint)x, (uint)y);
        bool ok = true;
        if (ztst == 0) ok = false;
        else if (ztst == 1) ok = true;
        else if (ztst == 2) ok = zz >= oldZ;
        else ok = zz > oldZ;
        if (!ok) return;
        if (writeZ) writePixel(zpsm, zbp, fbw, (uint)x, (uint)y, zz);
    }
    if (!writeFb) return;
    if (abe != 0 && (pabe == 0 || (a & 0x80) != 0)) {
        int3 cs = int3(r, g, b);
        int3 cd = int3((int)(dst & 255), (int)((dst >> 8) & 255), (int)((dst >> 16) & 255));
        int ad = (int)(dst >> 24);
        int C = bc == 0 ? a : (bc == 1 ? ad : (int)fix);
        int3 A = ba == 0 ? cs : (ba == 1 ? cd : int3(0, 0, 0));
        int3 B = bb == 0 ? cs : (bb == 1 ? cd : int3(0, 0, 0));
        int3 D = bd == 0 ? cs : (bd == 1 ? cd : int3(0, 0, 0));
        int3 o = (((A - B) * C) >> 7) + D;
        r = o.x; g = o.y; b = o.z;
    }
    if (colclamp != 0) {
        r = clamp(r, 0, 255); g = clamp(g, 0, 255); b = clamp(b, 0, 255);
    } else {
        r &= 255; g &= 255; b &= 255;
    }
    a = clamp(a, 0, 255);
    if (fba != 0) a |= 0x80;
    uint c32 = (uint)r | ((uint)g << 8) | ((uint)b << 16) | ((uint)a << 24);
    if (!writeAlpha) c32 = (c32 & 0xFFFFFF) | (dst & 0xFF000000);
    c32 = (c32 & ~fbmsk) | (dst & fbmsk);
    uint outv = c32;
    if (is16(fpsm))
        outv = ((c32 >> 3) & 0x1F) | (((c32 >> 11) & 0x1F) << 5) | (((c32 >> 19) & 0x1F) << 10) | ((c32 >> 31) << 15);
    writePixel(fpsm, fbp, fbw, (uint)x, (uint)y, outv);
}
