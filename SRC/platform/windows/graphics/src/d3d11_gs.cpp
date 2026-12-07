// GS local memory and drawing on the GPU through Direct3D 11 (docs/graphics-compatibility.md,
// "GPU renderer").
//
// Design (Decision): the 4 MB local memory is one raw buffer on the GPU, laid out exactly as
// GsLocalMemory (32-bit words), followed by the 512-entry CLUT buffer. Draws are rasterised by
// Direct3D (positions shifted by +0.5 so its pixel-centre samples fall on the GS's integer
// coordinates) into no render target at all: the pixel shader is a port of gs_raster.cpp's
// drawFragment/sampleTexture and gs_memory.cpp's swizzle, reading and writing the buffer through
// a rasterizer-ordered view, so overlapping primitives blend in submission order as on the GS.
// Uploads, local -> local copies and CLUT loads are compute shaders on the same buffer.
// Direct3D 11 orders UAV accesses between draws and dispatches, so the order of the GIF stream
// is kept across operations.
#include "p3fes/platform/d3d11_gs.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11_3.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace p3fes::platform {
namespace {

using Microsoft::WRL::ComPtr;
using graphics::GsDrawState;
using graphics::GsGpuTopology;
using graphics::GsGpuVertex;
using graphics::GsLocalMemory;
using graphics::Psm;

constexpr UINT kMemBytes = graphics::kGsMemoryBytes;
constexpr UINT kBufferBytes = kMemBytes + 512u * 4u; // + CLUT

// ---- HLSL -------------------------------------------------------------------------------------

// The swizzle and pixel access of gs_memory.cpp. `mem` is declared by the including shader.
constexpr const char* kCommon = R"(
static const uint CLUT_BASE = 4194304;
uint ldw(uint i) { return mem.Load((i & 0xFFFFF) << 2); }
void stw(uint i, uint v) { mem.Store((i & 0xFFFFF) << 2, v); }
void mergew(uint i, uint mask, uint v)
{
    uint a = (i & 0xFFFFF) << 2;
    uint o;
    mem.InterlockedAnd(a, ~mask, o);
    mem.InterlockedOr(a, v & mask, o);
}
uint block32(uint bx, uint by) { return (bx & 1) | ((by & 1) << 1) | (((bx >> 1) & 1) << 2) | (((by >> 1) & 1) << 3) | ((bx >> 2) << 4); }
uint block16(uint bx, uint by) { return (by & 1) | ((bx & 1) << 1) | (((by >> 1) & 1) << 2) | (((bx >> 1) & 1) << 3) | ((by >> 2) << 4); }
uint block16S(uint bx, uint by) { return (by & 1) | ((bx & 1) << 1) | (((by >> 2) & 1) << 2) | (((by >> 1) & 1) << 3) | (((bx >> 1) & 1) << 4); }
uint column32(uint x, uint y) { return (y >> 1) * 16 + (x >> 1) * 4 + (y & 1) * 2 + (x & 1); }
uint column16(uint x, uint y) { return (y >> 1) * 32 + ((x >> 1) & 3) * 8 + (y & 1) * 4 + (x & 1) * 2 + (x >> 3); }
uint column8(uint x, uint y)
{
    uint c = y >> 2, r = y & 3;
    uint k = (x & 7) ^ ((r >> 1) * 4) ^ ((c & 1) * 4);
    return c * 64 + (k & 1) * 4 + (k >> 1) * 16 + (x >> 3) * 2 + (r & 1) * 8 + (r >> 1);
}
uint column4(uint x, uint y)
{
    uint c = y >> 2, r = y & 3;
    uint k = (x & 7) ^ ((r >> 1) * 4) ^ ((c & 1) * 4);
    return c * 128 + (k & 1) * 8 + (k >> 1) * 32 + (x >> 3) * 2 + (r & 1) * 16 + (r >> 1);
}
bool is16(uint psm) { return psm == 0x02 || psm == 0x0A || psm == 0x32 || psm == 0x3A; }
uint pixelAddress(uint psm, uint bp, uint bw, uint x, uint y)
{
    x &= 2047;
    y &= 2047;
    uint bxor = psm >= 0x30 ? 0x18 : 0;
    uint l = 0; // 0 L32, 1 L16, 2 L16S, 3 L8, 4 L4
    if (psm == 0x02 || psm == 0x32) l = 1;
    else if (psm == 0x0A || psm == 0x3A) l = 2;
    else if (psm == 0x13) l = 3;
    else if (psm == 0x14) l = 4;
    // Page, block and in-block coordinates with constant shifts per layout (gs_memory.cpp's
    // info()). Observed: with the sizes held in variables and shifted by them, optimised shaders
    // put every odd page one page too far right on WARP; constant shifts do not.
    uint page, blk, col, upb;
    [branch] if (l == 0) {
        page = (y >> 5) * bw + (x >> 6);
        blk = block32((x >> 3) & 7, (y >> 3) & 3); col = column32(x & 7, y & 7); upb = 64;
    } else if (l == 1) {
        page = (y >> 6) * bw + (x >> 6);
        blk = block16((x >> 4) & 3, (y >> 3) & 7); col = column16(x & 15, y & 7); upb = 128;
    } else if (l == 2) {
        page = (y >> 6) * bw + (x >> 6);
        blk = block16S((x >> 4) & 3, (y >> 3) & 7); col = column16(x & 15, y & 7); upb = 128;
    } else if (l == 3) {
        page = (y >> 6) * (bw >> 1) + (x >> 7);
        blk = block32((x >> 4) & 7, (y >> 4) & 3); col = column8(x & 15, y & 15); upb = 256;
    } else {
        page = (y >> 7) * (bw >> 1) + (x >> 7);
        blk = block16((x >> 5) & 3, (y >> 4) & 7); col = column4(x & 31, y & 15); upb = 512;
    }
    uint block = (bp + page * 32 + (blk ^ bxor)) & 16383;
    return block * upb + col;
}
uint readPixel(uint psm, uint bp, uint bw, uint x, uint y)
{
    uint a = pixelAddress(psm, bp, bw, x, y);
    if (psm == 0x00 || psm == 0x30) return ldw(a);
    if (psm == 0x01 || psm == 0x31) return ldw(a) & 0xFFFFFF;
    if (is16(psm)) return (ldw(a >> 1) >> ((a & 1) * 16)) & 0xFFFF;
    if (psm == 0x13) return (ldw(a >> 2) >> ((a & 3) * 8)) & 0xFF;
    if (psm == 0x14) return (ldw(a >> 3) >> ((a & 7) * 4)) & 0xF;
    if (psm == 0x1B) return ldw(a) >> 24;
    if (psm == 0x24) return (ldw(a) >> 24) & 0xF;
    return ldw(a) >> 28;
}
// Pixels of the 32/24-bit layouts own their word; smaller ones share it with neighbours, which
// other threads may be writing at the same time, so those merge atomically.
void writePixel(uint psm, uint bp, uint bw, uint x, uint y, uint v)
{
    uint a = pixelAddress(psm, bp, bw, x, y);
    if (psm == 0x00 || psm == 0x30) stw(a, v);
    else if (psm == 0x01 || psm == 0x31) stw(a, (ldw(a) & 0xFF000000) | (v & 0xFFFFFF));
    else if (is16(psm)) { uint s = (a & 1) * 16; mergew(a >> 1, 0xFFFFu << s, v << s); }
    else if (psm == 0x13) { uint s = (a & 3) * 8; mergew(a >> 2, 0xFFu << s, v << s); }
    else if (psm == 0x14) { uint s = (a & 7) * 4; mergew(a >> 3, 0xFu << s, v << s); }
    else if (psm == 0x1B) mergew(a, 0xFF000000, v << 24);
    else if (psm == 0x24) mergew(a, 0x0F000000, v << 24);
    else mergew(a, 0xF0000000, v << 28);
}
)";

constexpr const char* kComputeHeader = "RWByteAddressBuffer mem : register(u0);\n";

constexpr const char* kUpload = R"(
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
)";

// Local -> local in two passes through a temporary buffer (gather, then scatter).
constexpr const char* kCopy = R"(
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
)";

constexpr const char* kClut = R"(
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
)";

constexpr const char* kVertex = R"(
struct VsIn { float2 xy : POSITION; float zf : ZF; uint zc : ZC; uint flags : FLAGS; float4 col : COLOR; float3 stq : STQ; float2 uv : UV; };
struct PsIn {
    float4 pos : SV_Position;
    noperspective float zf : ZF;
    nointerpolation uint zc : ZC;
    nointerpolation uint flags : FLAGS;
    noperspective float4 col : COLOR;
    nointerpolation float4 fcol : FCOLOR;
    noperspective float3 stq : STQ;
    noperspective float2 uv : UV;
};
PsIn main(VsIn v)
{
    PsIn o;
    o.pos = float4((v.xy.x + 0.5) / 1024.0 - 1.0, 1.0 - (v.xy.y + 0.5) / 1024.0, 0, 1);
    o.zf = v.zf;
    o.zc = v.zc;
    o.flags = v.flags;
    o.col = v.col;
    o.fcol = v.col;
    o.stq = v.stq;
    o.uv = v.uv;
    return o;
}
)";

// drawFragment/sampleTexture of gs_raster.cpp, statement for statement.
constexpr const char* kPixel = R"(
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
)";

// ---- host side --------------------------------------------------------------------------------

std::uint32_t bits(std::uint64_t v, unsigned lo, unsigned count)
{
    return static_cast<std::uint32_t>((v >> lo) & ((std::uint64_t{1} << count) - 1u));
}

struct GpuVertex {
    float x, y, zf;
    std::uint32_t zc, flags;
    float r, g, b, a, s, t, q, u, v;
};
static_assert(sizeof(GpuVertex) == 56);

struct DrawCb {
    std::uint32_t fpsm, fbp, fbw, zpsm;
    std::uint32_t zbp, zmsk, tme, fst;
    std::uint32_t abe, tpsm, tbp, tbw;
    std::int32_t tw, th;
    std::uint32_t tcc, tfx;
    std::uint32_t cpsm32, csa, lcm, mmag;
    std::uint32_t mmin, lodL;
    float lodK;
    std::uint32_t wms;
    std::uint32_t wmt;
    std::int32_t minu, maxu, minv;
    std::int32_t maxv;
    std::uint32_t aem, ta0, ta1;
    std::uint32_t ate, atst;
    std::int32_t aref;
    std::uint32_t afail;
    std::uint32_t date, datm, zte, ztst;
    std::uint32_t ba, bb, bc, bd;
    std::uint32_t fix, fba, pabe, colclamp;
    std::uint32_t fbmsk;
    std::int32_t sx0, sx1, sy0;
    std::int32_t sy1;
    std::uint32_t zmax, tri, iip;
};
static_assert(sizeof(DrawCb) == 224);

// The DrawState of gs_raster.cpp's rasterise(); false when the software rasteriser would not draw.
bool makeDrawCb(const GsDrawState& s, DrawCb& cb)
{
    cb = DrawCb{};
    const auto fpsm = graphics::psmFromField(bits(s.frame, 24, 6));
    if (!fpsm || graphics::transferBits(*fpsm) < 16) return false;
    const auto zpsm = graphics::psmFromField(bits(s.zbuf, 24, 4) | 0x30u).value_or(Psm::Z32);
    cb.fpsm = static_cast<std::uint32_t>(*fpsm);
    cb.fbp = bits(s.frame, 0, 9) * 32u;
    cb.fbw = bits(s.frame, 16, 6);
    cb.fbmsk = static_cast<std::uint32_t>(s.frame >> 32);
    cb.zpsm = static_cast<std::uint32_t>(zpsm);
    cb.zbp = bits(s.zbuf, 0, 9) * 32u;
    cb.zmsk = (bits(s.zbuf, 32, 1) != 0 || bits(s.test, 16, 1) == 0) ? 1u : 0u;
    const unsigned zbits = graphics::transferBits(zpsm);
    cb.zmax = zbits >= 32 ? 0xFFFFFFFFu : ((1u << zbits) - 1u);
    cb.tme = (s.attributes >> 4) & 1u;
    cb.abe = (s.attributes >> 6) & 1u;
    cb.fst = (s.attributes >> 8) & 1u;
    if (cb.tme) {
        const auto tpsm = graphics::psmFromField(bits(s.tex0, 20, 6));
        if (!tpsm) return false;
        cb.tpsm = static_cast<std::uint32_t>(*tpsm);
        cb.tbp = bits(s.tex0, 0, 14);
        cb.tbw = bits(s.tex0, 14, 6);
        cb.tw = static_cast<std::int32_t>(1u << std::min(10u, bits(s.tex0, 26, 4)));
        cb.th = static_cast<std::int32_t>(1u << std::min(10u, bits(s.tex0, 30, 4)));
    } else {
        cb.tw = cb.th = 1;
    }
    cb.tcc = bits(s.tex0, 34, 1);
    cb.tfx = bits(s.tex0, 35, 2);
    cb.cpsm32 = graphics::psmFromField(bits(s.tex0, 51, 4)).value_or(Psm::Ct32) == Psm::Ct32 ? 1u : 0u;
    cb.csa = bits(s.tex0, 56, 5);
    cb.lcm = bits(s.tex1, 0, 1);
    cb.mmag = bits(s.tex1, 5, 1);
    cb.mmin = bits(s.tex1, 6, 3);
    cb.lodL = bits(s.tex1, 19, 2);
    cb.lodK = static_cast<float>(static_cast<std::int32_t>(bits(s.tex1, 32, 12) << 20) >> 20) / 16.0f;
    cb.wms = bits(s.clamp, 0, 2);
    cb.wmt = bits(s.clamp, 2, 2);
    cb.minu = static_cast<std::int32_t>(bits(s.clamp, 4, 10));
    cb.maxu = static_cast<std::int32_t>(bits(s.clamp, 14, 10));
    cb.minv = static_cast<std::int32_t>(bits(s.clamp, 24, 10));
    cb.maxv = static_cast<std::int32_t>(bits(s.clamp, 34, 10));
    cb.ta0 = bits(s.texa, 0, 8);
    cb.aem = bits(s.texa, 15, 1);
    cb.ta1 = bits(s.texa, 32, 8);
    cb.ate = bits(s.test, 0, 1);
    cb.atst = bits(s.test, 1, 3);
    cb.aref = static_cast<std::int32_t>(bits(s.test, 4, 8));
    cb.afail = bits(s.test, 12, 2);
    cb.date = bits(s.test, 14, 1);
    cb.datm = bits(s.test, 15, 1);
    cb.zte = bits(s.test, 16, 1);
    cb.ztst = bits(s.test, 17, 2);
    cb.ba = bits(s.alpha, 0, 2);
    cb.bb = bits(s.alpha, 2, 2);
    cb.bc = bits(s.alpha, 4, 2);
    cb.bd = bits(s.alpha, 6, 2);
    cb.fix = bits(s.alpha, 32, 8);
    cb.fba = s.fba ? 1u : 0u;
    cb.pabe = s.pabe ? 1u : 0u;
    cb.colclamp = s.colclamp ? 1u : 0u;
    cb.sx0 = static_cast<std::int32_t>(bits(s.scissor, 0, 11));
    cb.sx1 = static_cast<std::int32_t>(bits(s.scissor, 16, 11));
    cb.sy0 = static_cast<std::int32_t>(bits(s.scissor, 32, 11));
    cb.sy1 = static_cast<std::int32_t>(bits(s.scissor, 48, 11));
    cb.iip = (s.attributes >> 3) & 1u;
    return true;
}

ComPtr<ID3DBlob> compile(const std::string& source, const char* target, const D3D_SHADER_MACRO* defines, std::string* error)
{
    ComPtr<ID3DBlob> code, err;
    if (FAILED(D3DCompile(source.data(), source.size(), "gs", defines, nullptr, "main", target,
                          D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err))) {
        if (error) *error = std::string(target) + ": " + (err ? static_cast<const char*>(err->GetBufferPointer()) : "compile failed");
        return nullptr;
    }
    return code;
}

class D3d11Gs final : public graphics::GsGpu {
public:
    bool init(bool warp, std::string* error, D3d11GsInfo* info)
    {
        auto fail = [&](const std::string& what) {
            if (error && error->empty()) *error = what;
            return false;
        };
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1};
        HRESULT hr = E_FAIL;
        if (!warp)
            hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 1, D3D11_SDK_VERSION, &device_,
                                   nullptr, &ctx_);
        if (FAILED(hr))
            hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 1, D3D11_SDK_VERSION, &device_, nullptr,
                                   &ctx_);
        if (FAILED(hr)) return fail("no Direct3D 11.1 device");
        D3D11_FEATURE_DATA_D3D11_OPTIONS2 o2{};
        if (SUCCEEDED(device_->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS2, &o2, sizeof o2))) rov_ = o2.ROVsSupported != 0;
        D3D11_FEATURE_DATA_D3D11_OPTIONS o1{};
        if (SUCCEEDED(device_->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &o1, sizeof o1)))
            doubles_ = o1.ExtendedDoublesShaderInstructions != 0;
        if (info) {
            ComPtr<IDXGIDevice> dxgi;
            ComPtr<IDXGIAdapter> adapter;
            DXGI_ADAPTER_DESC desc{};
            if (SUCCEEDED(device_.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&adapter)) && SUCCEEDED(adapter->GetDesc(&desc))) {
                for (const wchar_t* p = desc.Description; *p; ++p) info->adapter += static_cast<char>(*p < 128 ? *p : '?');
            }
            info->rasterizerOrdered = rov_;
            info->exactDivision = doubles_;
        }

        // Shaders.
        const std::string cs = std::string(kComputeHeader) + kCommon;
        auto up = compile(cs + kUpload, "cs_5_0", nullptr, error);
        auto cp = compile(cs + kCopy, "cs_5_0", nullptr, error);
        auto cl = compile(cs + kClut, "cs_5_0", nullptr, error);
        auto vs = compile(kVertex, "vs_5_0", nullptr, error);
        const std::string psHeader = rov_ ? "RasterizerOrderedByteAddressBuffer mem : register(u0);\n"
                                          : "RWByteAddressBuffer mem : register(u0);\n";
        const D3D_SHADER_MACRO useDouble[] = {{"USE_DOUBLE", "1"}, {nullptr, nullptr}};
        auto ps = compile(psHeader + kCommon + kPixel, "ps_5_0", doubles_ ? useDouble : nullptr, error);
        if (!up || !cp || !cl || !vs || !ps) return fail("shader compilation failed");
        if (FAILED(device_->CreateComputeShader(up->GetBufferPointer(), up->GetBufferSize(), nullptr, &csUpload_)) ||
            FAILED(device_->CreateComputeShader(cp->GetBufferPointer(), cp->GetBufferSize(), nullptr, &csCopy_)) ||
            FAILED(device_->CreateComputeShader(cl->GetBufferPointer(), cl->GetBufferSize(), nullptr, &csClut_)))
            return fail("compute shader creation failed");
        if (FAILED(device_->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &vs_)))
            return fail("vertex shader creation failed");
        if (FAILED(device_->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &ps_)))
            return fail("pixel shader creation failed");
        const D3D11_INPUT_ELEMENT_DESC layout[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"ZF", 0, DXGI_FORMAT_R32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"ZC", 0, DXGI_FORMAT_R32_UINT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"FLAGS", 0, DXGI_FORMAT_R32_UINT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"STQ", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 36, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"UV", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 48, D3D11_INPUT_PER_VERTEX_DATA, 0},
        };
        if (FAILED(device_->CreateInputLayout(layout, 7, vs->GetBufferPointer(), vs->GetBufferSize(), &layout_)))
            return fail("input layout creation failed");

        // The local memory (+ CLUT) as one raw buffer, and its readback copy.
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = kBufferBytes;
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        std::vector<std::uint32_t> zero(kBufferBytes / 4u, 0u);
        D3D11_SUBRESOURCE_DATA init{zero.data(), 0, 0};
        if (FAILED(device_->CreateBuffer(&bd, &init, &mem_))) return fail("local memory buffer creation failed");
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = DXGI_FORMAT_R32_TYPELESS;
        ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        ud.Buffer.NumElements = kBufferBytes / 4u;
        ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        if (FAILED(device_->CreateUnorderedAccessView(mem_.Get(), &ud, &memUav_))) return fail("local memory view creation failed");
        D3D11_BUFFER_DESC sd{};
        sd.ByteWidth = kMemBytes;
        sd.Usage = D3D11_USAGE_STAGING;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(device_->CreateBuffer(&sd, nullptr, &staging_))) return fail("readback buffer creation failed");

        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.DepthClipEnable = FALSE;
        if (FAILED(device_->CreateRasterizerState(&rd, &raster_))) return fail("rasterizer state creation failed");
        if (!makeConstantBuffer(sizeof(DrawCb), drawCb_) || !makeConstantBuffer(64, computeCb_))
            return fail("constant buffer creation failed");
        return true;
    }

    void draw(const GsDrawState& state, GsGpuTopology topology, std::span<const GsGpuVertex> vertices) override
    {
        if (vertices.empty()) return;
        if (!pending_.empty() && (!(state == state_) || topology != topology_)) flush();
        state_ = state;
        topology_ = topology;
        if (topology == GsGpuTopology::Triangles) {
            // One record per Direct3D triangle; a sprite's two triangles both carry its corners.
            for (std::size_t k = 0; k + 3 <= vertices.size(); k += 3) {
                const bool sprite = vertices[k].sprite;
                const std::size_t s0 = sprite ? (k / 6) * 6 : k;
                const GsGpuVertex* rv[3] = {&vertices[s0], sprite ? &vertices[s0 + 4] : &vertices[k + 1],
                                            sprite ? &vertices[s0 + 4] : &vertices[k + 2]};
                for (const GsGpuVertex* v : rv) {
                    float z;
                    std::memcpy(&z, &v->z, 4);
                    const float f[12] = {v->x, v->y, z, v->r, v->g, v->b, v->a, v->s, v->t, v->q, v->u, v->v};
                    records_.insert(records_.end(), f, f + 12);
                }
                float kind;
                const std::uint32_t kv = sprite ? 1u : 0u;
                std::memcpy(&kind, &kv, 4);
                records_.insert(records_.end(), {kind, 0.0f, 0.0f, 0.0f});
            }
        }
        for (const GsGpuVertex& v : vertices) {
            GpuVertex g{};
            g.x = v.x;
            g.y = v.y;
            g.zf = static_cast<float>(v.z);
            g.zc = v.z;
            g.flags = (v.flatZ ? 1u : 0u) | (v.flatColour ? 2u : 0u);
            g.r = v.r; g.g = v.g; g.b = v.b; g.a = v.a;
            g.s = v.s; g.t = v.t; g.q = v.q;
            g.u = v.u; g.v = v.v;
            pending_.push_back(g);
        }
        // Without rasterizer-ordered views the pixels of one draw call may land in any order,
        // so each primitive is its own draw call (Direct3D orders UAV writes between them).
        if (!rov_ || pending_.size() >= 65536) flush();
    }

    void loadClut(Psm cpsm, std::uint32_t cbp, bool t8, std::uint32_t csa) override
    {
        flush();
        const std::uint32_t p[4] = {static_cast<std::uint32_t>(cpsm), cbp, t8 ? 1u : 0u, csa};
        ctx_->UpdateSubresource(computeCb_.Get(), 0, nullptr, p, 0, 0);
        dispatch(csClut_.Get(), nullptr, nullptr, 1, 1);
    }

    void upload(Psm psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x0, std::uint32_t y0, std::uint32_t w,
                std::uint32_t first, std::span<const std::uint32_t> pixels) override
    {
        if (pixels.empty() || w == 0) return;
        flush();
        const auto count = static_cast<std::uint32_t>(pixels.size());
        if (!ensureStructured(uploadBuf_, uploadSrv_, nullptr, uploadCapacity_, count, false)) return;
        D3D11_BOX box{0, 0, 0, count * 4u, 1, 1};
        ctx_->UpdateSubresource(uploadBuf_.Get(), 0, &box, pixels.data(), 0, 0);
        const auto [gx, gy, stride] = grid(count);
        const std::uint32_t p[16] = {static_cast<std::uint32_t>(psm), bp, bw, x0, y0, w, first, count, stride};
        ctx_->UpdateSubresource(computeCb_.Get(), 0, nullptr, p, 0, 0);
        dispatch(csUpload_.Get(), uploadSrv_.Get(), nullptr, gx, gy);
    }

    void copy(std::uint64_t blt, std::uint64_t pos, std::uint64_t size) override
    {
        const auto spsm = graphics::psmFromField(bits(blt, 24, 6));
        const auto dpsm = graphics::psmFromField(bits(blt, 56, 6));
        if (!spsm || !dpsm || graphics::transferBits(*spsm) != graphics::transferBits(*dpsm)) return;
        const std::uint32_t w = bits(size, 0, 12), h = bits(size, 32, 12);
        if (w == 0 || h == 0) return;
        flush();
        const std::uint32_t count = w * h;
        if (!ensureStructured(tmpBuf_, nullptr, &tmpUav_, tmpCapacity_, count, true)) return;
        const auto [gx, gy, stride] = grid(count);
        for (std::uint32_t scatter = 0; scatter < 2; ++scatter) {
            const std::uint32_t p[16] = {static_cast<std::uint32_t>(*spsm), bits(blt, 0, 14), bits(blt, 16, 6),
                                         bits(pos, 0, 11), bits(pos, 16, 11), static_cast<std::uint32_t>(*dpsm),
                                         bits(blt, 32, 14), bits(blt, 48, 6), bits(pos, 32, 11), bits(pos, 48, 11),
                                         w, count, stride, scatter};
            ctx_->UpdateSubresource(computeCb_.Get(), 0, nullptr, p, 0, 0);
            dispatch(csCopy_.Get(), nullptr, tmpUav_.Get(), gx, gy);
        }
    }

    void download(GsLocalMemory& out) override
    {
        flush();
        D3D11_BOX box{0, 0, 0, kMemBytes, 1, 1};
        ctx_->CopySubresourceRegion(staging_.Get(), 0, 0, 0, 0, mem_.Get(), 0, &box);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(ctx_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &m))) return;
        const auto* w = static_cast<const std::uint32_t*>(m.pData);
        for (std::uint32_t i = 0; i < kMemBytes / 4u; ++i) out.setWord(i, w[i]);
        ctx_->Unmap(staging_.Get(), 0);
    }

    void uploadAll(const GsLocalMemory& in) override
    {
        flush();
        D3D11_BOX box{0, 0, 0, kMemBytes, 1, 1};
        ctx_->UpdateSubresource(mem_.Get(), 0, &box, in.words().data(), 0, 0);
    }

    [[nodiscard]] std::uint64_t drawCalls() const override { return drawCalls_; }

private:
    struct Grid {
        UINT gx, gy;
        std::uint32_t stride;
    };
    static Grid grid(std::uint32_t count)
    {
        const std::uint32_t groups = (count + 255u) / 256u;
        const std::uint32_t gx = std::min<std::uint32_t>(groups, 32768u);
        return {gx, (groups + gx - 1u) / gx, gx * 256u};
    }

    bool makeConstantBuffer(UINT bytes, ComPtr<ID3D11Buffer>& out)
    {
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = bytes;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        return SUCCEEDED(device_->CreateBuffer(&d, nullptr, &out));
    }

    bool ensureStructured(ComPtr<ID3D11Buffer>& buf, ComPtr<ID3D11ShaderResourceView>& srv, ComPtr<ID3D11UnorderedAccessView>* uav,
                          std::uint32_t& capacity, std::uint32_t count, bool writable)
    {
        if (count <= capacity && buf) return true;
        const std::uint32_t n = std::max(count, std::max(capacity * 2u, 4096u));
        buf.Reset();
        srv.Reset();
        if (uav) uav->Reset();
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = n * 4u;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = writable ? D3D11_BIND_UNORDERED_ACCESS : D3D11_BIND_SHADER_RESOURCE;
        d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        d.StructureByteStride = 4;
        if (FAILED(device_->CreateBuffer(&d, nullptr, &buf))) return false;
        if (writable) {
            if (FAILED(device_->CreateUnorderedAccessView(buf.Get(), nullptr, uav->GetAddressOf()))) return false;
        } else if (FAILED(device_->CreateShaderResourceView(buf.Get(), nullptr, &srv))) {
            return false;
        }
        capacity = n;
        return true;
    }
    bool ensureStructured(ComPtr<ID3D11Buffer>& buf, std::nullptr_t, ComPtr<ID3D11UnorderedAccessView>* uav,
                          std::uint32_t& capacity, std::uint32_t count, bool writable)
    {
        ComPtr<ID3D11ShaderResourceView> none;
        return ensureStructured(buf, none, uav, capacity, count, writable);
    }

    void dispatch(ID3D11ComputeShader* cs, ID3D11ShaderResourceView* srv, ID3D11UnorderedAccessView* extra, UINT gx, UINT gy)
    {
        ID3D11UnorderedAccessView* uavs[2] = {memUav_.Get(), extra};
        ctx_->OMSetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, 0, nullptr, nullptr); // unbind from PS
        ctx_->CSSetShader(cs, nullptr, 0);
        ctx_->CSSetConstantBuffers(0, 1, computeCb_.GetAddressOf());
        ctx_->CSSetShaderResources(0, 1, &srv);
        ctx_->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
        ctx_->Dispatch(gx, gy, 1);
        ID3D11UnorderedAccessView* none[2] = {nullptr, nullptr};
        ctx_->CSSetUnorderedAccessViews(0, 2, none, nullptr);
    }

    void flush()
    {
        if (pending_.empty()) return;
        DrawCb cb;
        if (!makeDrawCb(state_, cb)) {
            pending_.clear();
            records_.clear();
            return;
        }
        const auto bytes = static_cast<UINT>(pending_.size() * sizeof(GpuVertex));
        if (!vb_ || bytes > vbBytes_) {
            vb_.Reset();
            D3D11_BUFFER_DESC d{};
            d.ByteWidth = std::max<UINT>(bytes, 1u << 20);
            d.Usage = D3D11_USAGE_DYNAMIC;
            d.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            if (FAILED(device_->CreateBuffer(&d, nullptr, &vb_))) {
                pending_.clear();
                records_.clear();
                return;
            }
            vbBytes_ = d.ByteWidth;
        }
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(ctx_->Map(vb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            pending_.clear();
            records_.clear();
            return;
        }
        std::memcpy(m.pData, pending_.data(), bytes);
        ctx_->Unmap(vb_.Get(), 0);
        cb.tri = topology_ == GsGpuTopology::Triangles ? 1u : 0u;
        ctx_->UpdateSubresource(drawCb_.Get(), 0, nullptr, &cb, 0, 0);
        ID3D11ShaderResourceView* recSrv = nullptr;
        if (cb.tri) {
            const auto recBytes = static_cast<UINT>(records_.size() * sizeof(float));
            if (!recBuf_ || recBytes > recBytes_) {
                recBuf_.Reset();
                recSrv_.Reset();
                D3D11_BUFFER_DESC d{};
                d.ByteWidth = std::max<UINT>(recBytes, 1u << 20);
                d.Usage = D3D11_USAGE_DYNAMIC;
                d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
                d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
                d.StructureByteStride = 16;
                if (FAILED(device_->CreateBuffer(&d, nullptr, &recBuf_)) ||
                    FAILED(device_->CreateShaderResourceView(recBuf_.Get(), nullptr, &recSrv_))) {
                    pending_.clear();
                    records_.clear();
                    return;
                }
                recBytes_ = d.ByteWidth;
            }
            D3D11_MAPPED_SUBRESOURCE rm{};
            if (FAILED(ctx_->Map(recBuf_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &rm))) {
                pending_.clear();
                records_.clear();
                return;
            }
            std::memcpy(rm.pData, records_.data(), recBytes);
            ctx_->Unmap(recBuf_.Get(), 0);
            recSrv = recSrv_.Get();
        }

        const UINT stride = sizeof(GpuVertex), offset = 0;
        ctx_->IASetInputLayout(layout_.Get());
        ctx_->IASetVertexBuffers(0, 1, vb_.GetAddressOf(), &stride, &offset);
        ctx_->IASetPrimitiveTopology(topology_ == GsGpuTopology::Points ? D3D11_PRIMITIVE_TOPOLOGY_POINTLIST
                                                                        : D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx_->VSSetShader(vs_.Get(), nullptr, 0);
        ctx_->PSSetShader(ps_.Get(), nullptr, 0);
        ctx_->PSSetConstantBuffers(0, 1, drawCb_.GetAddressOf());
        ctx_->PSSetShaderResources(0, 1, &recSrv);
        ctx_->RSSetState(raster_.Get());
        const D3D11_VIEWPORT vp{0, 0, 2048, 2048, 0, 1};
        ctx_->RSSetViewports(1, &vp);
        ctx_->OMSetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, 1, memUav_.GetAddressOf(), nullptr);
        ctx_->Draw(static_cast<UINT>(pending_.size()), 0);
        ++drawCalls_;
        pending_.clear();
        records_.clear();
    }

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> ctx_;
    ComPtr<ID3D11Buffer> mem_, staging_, drawCb_, computeCb_, vb_, uploadBuf_, tmpBuf_;
    ComPtr<ID3D11UnorderedAccessView> memUav_, tmpUav_;
    ComPtr<ID3D11ShaderResourceView> uploadSrv_;
    ComPtr<ID3D11ComputeShader> csUpload_, csCopy_, csClut_;
    ComPtr<ID3D11VertexShader> vs_;
    ComPtr<ID3D11PixelShader> ps_;
    ComPtr<ID3D11InputLayout> layout_;
    ComPtr<ID3D11RasterizerState> raster_;
    UINT vbBytes_ = 0;
    std::uint32_t uploadCapacity_ = 0, tmpCapacity_ = 0;
    bool rov_ = false;
    GsDrawState state_;
    GsGpuTopology topology_ = GsGpuTopology::Triangles;
    std::vector<GpuVertex> pending_;
    std::vector<float> records_;
    ComPtr<ID3D11Buffer> recBuf_;
    ComPtr<ID3D11ShaderResourceView> recSrv_;
    UINT recBytes_ = 0;
    bool doubles_ = false;
    std::uint64_t drawCalls_ = 0;
};

} // namespace

std::unique_ptr<graphics::GsGpu> openD3d11Gs(bool warp, std::string* error, D3d11GsInfo* info)
{
    auto gs = std::make_unique<D3d11Gs>();
    if (!gs->init(warp, error, info)) return nullptr;
    return gs;
}

} // namespace p3fes::platform
