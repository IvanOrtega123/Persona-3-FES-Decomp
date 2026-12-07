// Software reference rasteriser for GsCore (docs/graphics-compatibility.md, "Rasteriser").
//
// Fact (GS User's Manual ch. 3-5, ps2tek "GS Rasterization"/"GS Textures"/"GS Pixel Pipeline"):
// register layouts used below (XYOFFSET, SCISSOR, FRAME, ZBUF, TEST, ALPHA, TEX0, CLAMP, TEXA,
// FBA, PABE, COLCLAMP), the blend equation Cv = ((A - B) * C >> 7) + D, the texture functions
// MODULATE/DECAL/HIGHLIGHT/HIGHLIGHT2, the TEXA expansion of 24/16-bit texels, CLUT loading on
// TEX0 writes (CLD) and the CSM1 CLUT layout.
//
// Decisions (stated, checked against nothing yet): a pixel (x, y) is covered when its integer
// coordinate lies inside the primitive with a top-left rule (x0 <= x < x1 for sprites); texture
// sampling uses TEX1: LOD = K (LCM 1) or log2(1/Q) * 2^L + K (LCM 0, Q = 1 with FST), MMAG when
// LOD <= 0 else MMIN, bilinear on the base level only (no mipmap levels are read: MMIN 2/4 act as
// nearest, 3/5 as linear); bilinear uses texel centres (coordinate - 0.5) and 4-bit weights; fog, dithering,
// anti-aliasing, SCANMSK and CSM2 (TEXCLUT) are not applied; FBMSK on 16-bit frames is applied in
// 32-bit colour space before conversion. Unsupported cases are reported through unsupported().
#include "p3fes/graphics/gs_core.hpp"
#include "p3fes/graphics/gs_gpu.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace p3fes::graphics {
namespace {

std::uint32_t bits(std::uint64_t v, unsigned lo, unsigned count)
{
    return static_cast<std::uint32_t>((v >> lo) & ((std::uint64_t{1} << count) - 1u));
}

float asFloat(std::uint32_t u)
{
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}

std::uint32_t expand16(std::uint32_t c, std::uint64_t texa, bool texture)
{
    const std::uint32_t r = (c & 0x1Fu) << 3, g = ((c >> 5) & 0x1Fu) << 3, b = ((c >> 10) & 0x1Fu) << 3;
    std::uint32_t a;
    if (!texture) a = (c & 0x8000u) ? 0x80u : 0u;
    else if (bits(texa, 15, 1) && (c & 0x7FFFu) == 0 && !(c & 0x8000u)) a = 0;
    else a = (c & 0x8000u) ? bits(texa, 32, 8) : bits(texa, 0, 8);
    return r | (g << 8) | (b << 16) | (a << 24);
}

std::uint8_t clampByte(std::int32_t v) { return static_cast<std::uint8_t>(std::clamp(v, 0, 255)); }

} // namespace

struct GsCore::Fragment {
    std::int32_t x = 0, y = 0;
    std::uint32_t z = 0;
    std::int32_t r = 0, g = 0, b = 0, a = 0;
    float s = 0, t = 0, q = 1; // FST = 0
    float u = 0, v = 0;        // FST = 1, texels
};

struct GsCore::DrawState {
    std::uint16_t attr = 0;
    bool tme = false, fst = false, abe = false, iip = false;
    std::uint64_t frame = 0, zbuf = 0, test = 0, alpha = 0, tex0 = 0, tex1 = 0, clamp = 0, texa = 0;
    std::int32_t sx0 = 0, sx1 = 0, sy0 = 0, sy1 = 0; // scissor, inclusive
    std::int32_t ofx = 0, ofy = 0;                   // 12.4
    Psm fpsm = Psm::Ct32, zpsm = Psm::Z32, tpsm = Psm::Ct32;
    std::uint32_t fbp = 0, fbw = 0, zbp = 0, tbp = 0, tbw = 0, tw = 1, th = 1;
    bool zmsk = false, fba = false, pabe = false, colclamp = true;
};

void GsCore::loadClut(std::uint64_t tex0)
{
    const std::uint32_t cld = bits(tex0, 61, 3), cbp = bits(tex0, 37, 14);
    bool load = false;
    switch (cld) {
    case 1: load = true; break;
    case 2: load = true; cbp0_ = cbp; break;
    case 3: load = true; cbp1_ = cbp; break;
    case 4: load = cbp != cbp0_; cbp0_ = cbp; break;
    case 5: load = cbp != cbp1_; cbp1_ = cbp; break;
    default: break;
    }
    if (!load) return;
    const auto tpsm = psmFromField(bits(tex0, 20, 6));
    const auto cpsm = psmFromField(bits(tex0, 51, 4));
    if (!tpsm || !cpsm) return;
    if (bits(tex0, 55, 1)) {
        note("CLUT storage mode CSM2 (TEXCLUT) is not implemented");
        return;
    }
    const bool t8 = *tpsm == Psm::T8 || *tpsm == Psm::T8H;
    const std::uint32_t csa = bits(tex0, 56, 5);
    if (gpu_) gpu_->loadClut(*cpsm, cbp, t8, csa);
    const std::uint32_t entries = t8 ? 256u : 16u;
    for (std::uint32_t i = 0; i < entries; ++i) {
        std::uint32_t x, y;
        if (t8) { // CSM1: 16x16, bits 3 and 4 of the index swapped
            x = (i & 7u) | ((i & 0x10u) ? 8u : 0u);
            y = ((i >> 5) << 1) | ((i & 8u) ? 1u : 0u);
        } else { // 8x2
            x = i & 7u;
            y = i >> 3;
        }
        const std::uint32_t slot = t8 ? i : ((csa * 16u + i) & 511u);
        clut_[slot] = memory_.readPixel(*cpsm, cbp, 1, x, y);
    }
}

std::uint32_t GsCore::sampleTexture(const DrawState& st, std::int32_t u, std::int32_t v) const
{
    auto wrap = [](std::int32_t c, std::uint32_t mode, std::int32_t size, std::int32_t mn, std::int32_t mx) {
        switch (mode) {
        case 0: return c & (size - 1);
        case 1: return std::clamp(c, 0, size - 1);
        case 2: return std::clamp(c, mn, mx);
        default: return (c & mn) | mx; // region repeat: MIN is the mask, MAX the fixed bits
        }
    };
    u = wrap(u, bits(st.clamp, 0, 2), static_cast<std::int32_t>(st.tw), static_cast<std::int32_t>(bits(st.clamp, 4, 10)),
             static_cast<std::int32_t>(bits(st.clamp, 14, 10)));
    v = wrap(v, bits(st.clamp, 2, 2), static_cast<std::int32_t>(st.th), static_cast<std::int32_t>(bits(st.clamp, 24, 10)),
             static_cast<std::int32_t>(bits(st.clamp, 34, 10)));
    const std::uint32_t raw = memory_.readPixel(st.tpsm, st.tbp, st.tbw, static_cast<std::uint32_t>(u), static_cast<std::uint32_t>(v));
    switch (st.tpsm) {
    case Psm::Ct32: return raw;
    case Psm::Ct24: {
        const std::uint32_t a = (bits(st.texa, 15, 1) && raw == 0) ? 0u : bits(st.texa, 0, 8);
        return raw | (a << 24);
    }
    case Psm::Ct16: case Psm::Ct16S: return expand16(raw, st.texa, true);
    default: break;
    }
    // Indexed.
    const auto cpsm = psmFromField(bits(st.tex0, 51, 4)).value_or(Psm::Ct32);
    const std::uint32_t csa = bits(st.tex0, 56, 5);
    const bool t8 = st.tpsm == Psm::T8 || st.tpsm == Psm::T8H;
    const std::uint32_t entry = clut_[t8 ? raw : ((csa * 16u + raw) & 511u)];
    return cpsm == Psm::Ct32 ? entry : expand16(entry, st.texa, true);
}

void GsCore::drawFragment(const DrawState& st, const Fragment& f)
{
    if (f.x < st.sx0 || f.x > st.sx1 || f.y < st.sy0 || f.y > st.sy1) return;
    const auto x = static_cast<std::uint32_t>(f.x), y = static_cast<std::uint32_t>(f.y);
    std::int32_t r = f.r, g = f.g, b = f.b, a = f.a;

    if (st.tme) {
        float fu, fv, q = 1.0f;
        if (st.fst) {
            fu = f.u;
            fv = f.v;
        } else {
            q = f.q != 0.0f ? f.q : 1.0f;
            fu = f.s / q * static_cast<float>(st.tw);
            fv = f.t / q * static_cast<float>(st.th);
        }
        // LOD and filter (TEX1: LCM 0, MMAG 5, MMIN 8:6, L 20:19, K 43:32 signed 7.4).
        const auto k = static_cast<float>(static_cast<std::int32_t>(bits(st.tex1, 32, 12) << 20) >> 20) / 16.0f;
        float lod = k;
        if (!bits(st.tex1, 0, 1) && !st.fst) lod = std::log2(1.0f / std::fabs(q)) * static_cast<float>(1u << bits(st.tex1, 19, 2)) + k;
        const std::uint32_t mmin = bits(st.tex1, 6, 3);
        const bool linear = lod <= 0.0f ? bits(st.tex1, 5, 1) != 0 : (mmin == 1 || mmin == 3 || mmin == 5);
        std::uint32_t t;
        if (!linear) {
            t = sampleTexture(st, static_cast<std::int32_t>(std::floor(fu)), static_cast<std::int32_t>(std::floor(fv)));
        } else {
            const auto U = static_cast<std::int32_t>(std::floor(fu * 16.0f)) - 8, V = static_cast<std::int32_t>(std::floor(fv * 16.0f)) - 8;
            const std::int32_t u0 = U >> 4, v0 = V >> 4, wu = U & 15, wv = V & 15;
            const std::uint32_t c00 = sampleTexture(st, u0, v0), c10 = sampleTexture(st, u0 + 1, v0);
            const std::uint32_t c01 = sampleTexture(st, u0, v0 + 1), c11 = sampleTexture(st, u0 + 1, v0 + 1);
            t = 0;
            for (unsigned sh = 0; sh < 32; sh += 8) {
                auto ch = [&](std::uint32_t c) { return static_cast<std::int32_t>((c >> sh) & 0xFFu); };
                const std::int32_t top = ch(c00) * (16 - wu) + ch(c10) * wu, bot = ch(c01) * (16 - wu) + ch(c11) * wu;
                t |= static_cast<std::uint32_t>((top * (16 - wv) + bot * wv) >> 8) << sh;
            }
        }
        const std::int32_t tr = t & 0xFF, tg = (t >> 8) & 0xFF, tb = (t >> 16) & 0xFF, ta = t >> 24;
        const bool tcc = bits(st.tex0, 34, 1) != 0;
        switch (bits(st.tex0, 35, 2)) {
        case 0: // MODULATE
            r = std::min(255, (tr * r) >> 7); g = std::min(255, (tg * g) >> 7); b = std::min(255, (tb * b) >> 7);
            if (tcc) a = std::min(255, (ta * a) >> 7);
            break;
        case 1: // DECAL
            r = tr; g = tg; b = tb;
            if (tcc) a = ta;
            break;
        case 2: // HIGHLIGHT
            r = std::min(255, ((tr * r) >> 7) + a); g = std::min(255, ((tg * g) >> 7) + a); b = std::min(255, ((tb * b) >> 7) + a);
            if (tcc) a = std::min(255, ta + a);
            break;
        default: // HIGHLIGHT2
            r = std::min(255, ((tr * r) >> 7) + a); g = std::min(255, ((tg * g) >> 7) + a); b = std::min(255, ((tb * b) >> 7) + a);
            if (tcc) a = ta;
            break;
        }
    }

    bool writeFb = true, writeZ = !st.zmsk, writeAlpha = true;
    // Alpha test.
    if (bits(st.test, 0, 1)) {
        const std::int32_t aref = static_cast<std::int32_t>(bits(st.test, 4, 8));
        bool pass = true;
        switch (bits(st.test, 1, 3)) {
        case 0: pass = false; break;
        case 1: pass = true; break;
        case 2: pass = a < aref; break;
        case 3: pass = a <= aref; break;
        case 4: pass = a == aref; break;
        case 5: pass = a >= aref; break;
        case 6: pass = a > aref; break;
        default: pass = a != aref; break;
        }
        if (!pass) {
            switch (bits(st.test, 12, 2)) {
            case 0: return; // KEEP
            case 1: writeZ = false; break; // FB_ONLY
            case 2: writeFb = false; break; // ZB_ONLY
            default: writeZ = false; writeAlpha = false; break; // RGB_ONLY
            }
        }
    }
    // Destination colour.
    const std::uint32_t old = memory_.readPixel(st.fpsm, st.fbp, st.fbw, x, y);
    std::uint32_t dst;
    if (st.fpsm == Psm::Ct32) dst = old;
    else if (st.fpsm == Psm::Ct24 || st.fpsm == Psm::Z24 || st.fpsm == Psm::Z32) dst = (old & 0xFFFFFFu) | 0x80000000u;
    else dst = expand16(old, 0, false);
    // Destination alpha test.
    if (bits(st.test, 14, 1) && ((dst >> 31) & 1u) != bits(st.test, 15, 1)) return;
    // Depth test.
    if (bits(st.test, 16, 1)) {
        const unsigned zbits = transferBits(st.zpsm) == 32 ? 32 : transferBits(st.zpsm);
        const std::uint32_t zmax = zbits == 32 ? 0xFFFFFFFFu : ((1u << zbits) - 1u);
        const std::uint32_t z = std::min(f.z, zmax);
        const std::uint32_t oldZ = memory_.readPixel(st.zpsm, st.zbp, st.fbw, x, y);
        bool pass = true;
        switch (bits(st.test, 17, 2)) {
        case 0: pass = false; break;
        case 1: pass = true; break;
        case 2: pass = z >= oldZ; break;
        default: pass = z > oldZ; break;
        }
        if (!pass) return;
        if (writeZ) memory_.writePixel(st.zpsm, st.zbp, st.fbw, x, y, z);
    } // ZTE = 0: no depth test and no Z write (Decision, as PCSX2; zmsk is set for it)
    if (!writeFb) return;
    // Blending.
    if (st.abe && (!st.pabe || (a & 0x80))) {
        const std::int32_t cs[3] = {r, g, b}, cd[3] = {static_cast<std::int32_t>(dst & 0xFF),
                                                       static_cast<std::int32_t>((dst >> 8) & 0xFF),
                                                       static_cast<std::int32_t>((dst >> 16) & 0xFF)};
        const std::int32_t ad = static_cast<std::int32_t>(dst >> 24);
        const std::uint32_t sa = bits(st.alpha, 0, 2), sb = bits(st.alpha, 2, 2), sc = bits(st.alpha, 4, 2), sd = bits(st.alpha, 6, 2);
        const std::int32_t c = sc == 0 ? a : sc == 1 ? ad : static_cast<std::int32_t>(bits(st.alpha, 32, 8));
        std::int32_t out[3];
        for (int i = 0; i < 3; ++i) {
            auto pick = [&](std::uint32_t sel) { return sel == 0 ? cs[i] : sel == 1 ? cd[i] : 0; };
            out[i] = (((pick(sa) - pick(sb)) * c) >> 7) + pick(sd);
        }
        r = out[0]; g = out[1]; b = out[2];
    }
    if (st.colclamp) {
        r = clampByte(r); g = clampByte(g); b = clampByte(b);
    } else {
        r &= 0xFF; g &= 0xFF; b &= 0xFF;
    }
    a = std::clamp(a, 0, 255);
    if (st.fba) a |= 0x80;
    std::uint32_t c32 = static_cast<std::uint32_t>(r) | (static_cast<std::uint32_t>(g) << 8) |
                        (static_cast<std::uint32_t>(b) << 16) | (static_cast<std::uint32_t>(a) << 24);
    if (!writeAlpha) c32 = (c32 & 0xFFFFFFu) | (dst & 0xFF000000u);
    const auto fbmsk = static_cast<std::uint32_t>(st.frame >> 32);
    c32 = (c32 & ~fbmsk) | (dst & fbmsk);
    std::uint32_t outv = c32;
    if (transferBits(st.fpsm) == 16)
        outv = ((c32 >> 3) & 0x1Fu) | (((c32 >> 11) & 0x1Fu) << 5) | (((c32 >> 19) & 0x1Fu) << 10) | ((c32 >> 31) << 15);
    memory_.writePixel(st.fpsm, st.fbp, st.fbw, x, y, outv);
    ++pixels_;
}

void GsCore::rasterise(const GsPrimitive& p)
{
    DrawState st;
    st.attr = p.attributes;
    st.iip = (st.attr >> 3) & 1u;
    st.tme = (st.attr >> 4) & 1u;
    st.abe = (st.attr >> 6) & 1u;
    st.fst = (st.attr >> 8) & 1u;
    const unsigned ctx = (st.attr >> 9) & 1u;
    st.frame = regs_[gsreg::Frame_1 + ctx];
    st.zbuf = regs_[gsreg::Zbuf_1 + ctx];
    st.test = regs_[gsreg::Test_1 + ctx];
    st.alpha = regs_[gsreg::Alpha_1 + ctx];
    st.tex0 = regs_[gsreg::Tex0_1 + ctx];
    st.tex1 = regs_[gsreg::Tex1_1 + ctx];
    st.clamp = regs_[gsreg::Clamp_1 + ctx];
    st.texa = regs_[gsreg::Texa];
    st.fba = bits(regs_[gsreg::Fba_1 + ctx], 0, 1) != 0;
    st.pabe = bits(regs_[gsreg::Pabe], 0, 1) != 0;
    st.colclamp = bits(regs_[gsreg::ColClamp], 0, 1) != 0;
    const std::uint64_t sc = regs_[gsreg::Scissor_1 + ctx], xyo = regs_[gsreg::XyOffset_1 + ctx];
    st.sx0 = static_cast<std::int32_t>(bits(sc, 0, 11));
    st.sx1 = static_cast<std::int32_t>(bits(sc, 16, 11));
    st.sy0 = static_cast<std::int32_t>(bits(sc, 32, 11));
    st.sy1 = static_cast<std::int32_t>(bits(sc, 48, 11));
    st.ofx = static_cast<std::int32_t>(bits(xyo, 0, 16));
    st.ofy = static_cast<std::int32_t>(bits(xyo, 32, 16));
    const auto fpsm = psmFromField(bits(st.frame, 24, 6));
    const auto zpsm = psmFromField(bits(st.zbuf, 24, 4) | 0x30u);
    if (!fpsm || transferBits(*fpsm) < 16) {
        note("draw into a frame buffer with PSM " + std::to_string(bits(st.frame, 24, 6)) + " (not implemented)");
        return;
    }
    st.fpsm = *fpsm;
    st.zpsm = zpsm.value_or(Psm::Z32);
    st.fbp = bits(st.frame, 0, 9) * 32u;
    st.fbw = bits(st.frame, 16, 6);
    st.zbp = bits(st.zbuf, 0, 9) * 32u;
    st.zmsk = bits(st.zbuf, 32, 1) != 0 || bits(st.test, 16, 1) == 0;
    if (st.tme) {
        const auto tpsm = psmFromField(bits(st.tex0, 20, 6));
        if (!tpsm) {
            note("texture with unknown PSM");
            return;
        }
        st.tpsm = *tpsm;
        st.tbp = bits(st.tex0, 0, 14);
        st.tbw = bits(st.tex0, 14, 6);
        st.tw = 1u << std::min(10u, bits(st.tex0, 26, 4));
        st.th = 1u << std::min(10u, bits(st.tex0, 30, 4));
    }

    struct V {
        float x, y; // pixels
        std::uint32_t z;
        float r, g, b, a, s, t, q, u, v;
    };
    auto vert = [&](const GsVertex& gv) {
        V o{};
        o.x = static_cast<float>(static_cast<std::int32_t>(gv.xyz & 0xFFFFu) - st.ofx) / 16.0f;
        o.y = static_cast<float>(static_cast<std::int32_t>((gv.xyz >> 16) & 0xFFFFu) - st.ofy) / 16.0f;
        o.z = gv.hasFog ? static_cast<std::uint32_t>((gv.xyz >> 32) & 0xFFFFFFu) : static_cast<std::uint32_t>(gv.xyz >> 32);
        o.r = static_cast<float>(gv.rgbaq & 0xFF);
        o.g = static_cast<float>((gv.rgbaq >> 8) & 0xFF);
        o.b = static_cast<float>((gv.rgbaq >> 16) & 0xFF);
        o.a = static_cast<float>((gv.rgbaq >> 24) & 0xFF);
        o.q = asFloat(static_cast<std::uint32_t>(gv.rgbaq >> 32));
        o.s = asFloat(static_cast<std::uint32_t>(gv.st));
        o.t = asFloat(static_cast<std::uint32_t>(gv.st >> 32));
        o.u = static_cast<float>(gv.uv & 0x3FFFu) / 16.0f;
        o.v = static_cast<float>((gv.uv >> 16) & 0x3FFFu) / 16.0f;
        return o;
    };
    auto frag = [&](std::int32_t x, std::int32_t y, const V& c, const V& tex) {
        Fragment f;
        f.x = x;
        f.y = y;
        f.z = c.z;
        f.r = static_cast<std::int32_t>(c.r);
        f.g = static_cast<std::int32_t>(c.g);
        f.b = static_cast<std::int32_t>(c.b);
        f.a = static_cast<std::int32_t>(c.a);
        f.s = tex.s;
        f.t = tex.t;
        f.q = tex.q;
        f.u = tex.u;
        f.v = tex.v;
        return f;
    };

    switch (p.type) {
    case PrimType::Sprite: {
        const V a = vert(p.vertices[0]), b = vert(p.vertices[1]);
        const float x0 = std::min(a.x, b.x), x1 = std::max(a.x, b.x), y0 = std::min(a.y, b.y), y1 = std::max(a.y, b.y);
        const auto ix0 = static_cast<std::int32_t>(std::ceil(x0)), ix1 = static_cast<std::int32_t>(std::ceil(x1));
        const auto iy0 = static_cast<std::int32_t>(std::ceil(y0)), iy1 = static_cast<std::int32_t>(std::ceil(y1));
        const float dx = b.x - a.x, dy = b.y - a.y;
        for (std::int32_t y = std::max(iy0, st.sy0); y < std::min(iy1, st.sy1 + 1); ++y) {
            const float ty = dy != 0 ? (static_cast<float>(y) - a.y) / dy : 0.0f;
            for (std::int32_t x = std::max(ix0, st.sx0); x < std::min(ix1, st.sx1 + 1); ++x) {
                const float tx = dx != 0 ? (static_cast<float>(x) - a.x) / dx : 0.0f;
                V t = b;
                t.u = a.u + (b.u - a.u) * tx;
                t.v = a.v + (b.v - a.v) * ty;
                t.s = a.s + (b.s - a.s) * tx;
                t.t = a.t + (b.t - a.t) * ty;
                t.q = b.q;
                drawFragment(st, frag(x, y, b, t));
            }
        }
        break;
    }
    case PrimType::Triangle:
    case PrimType::TriangleStrip:
    case PrimType::TriangleFan: {
        const V v0 = vert(p.vertices[0]), v1 = vert(p.vertices[1]), v2 = vert(p.vertices[2]);
        const float area = (v1.x - v0.x) * (v2.y - v0.y) - (v2.x - v0.x) * (v1.y - v0.y);
        if (area == 0.0f) break;
        const auto bx0 = std::max(st.sx0, static_cast<std::int32_t>(std::ceil(std::min({v0.x, v1.x, v2.x}))));
        const auto bx1 = std::min(st.sx1, static_cast<std::int32_t>(std::ceil(std::max({v0.x, v1.x, v2.x}))) - 1);
        const auto by0 = std::max(st.sy0, static_cast<std::int32_t>(std::ceil(std::min({v0.y, v1.y, v2.y}))));
        const auto by1 = std::min(st.sy1, static_cast<std::int32_t>(std::ceil(std::max({v0.y, v1.y, v2.y}))) - 1);
        // Top-left rule on edge functions normalised to positive area.
        auto edge = [&](const V& a, const V& b, float px, float py) {
            const float e = ((b.x - a.x) * (py - a.y) - (b.y - a.y) * (px - a.x)) / area;
            return e;
        };
        auto owns = [&](const V& a, const V& b, float e) {
            if (e > 0) return true;
            if (e < 0) return false;
            const float ex = (b.x - a.x) * (area > 0 ? 1.0f : -1.0f), ey = (b.y - a.y) * (area > 0 ? 1.0f : -1.0f);
            return (ey < 0) || (ey == 0 && ex > 0); // top or left edge
        };
        for (std::int32_t y = by0; y <= by1; ++y) {
            for (std::int32_t x = bx0; x <= bx1; ++x) {
                const float px = static_cast<float>(x), py = static_cast<float>(y);
                const float w0 = edge(v1, v2, px, py), w1 = edge(v2, v0, px, py), w2 = edge(v0, v1, px, py);
                if (!owns(v1, v2, w0) || !owns(v2, v0, w1) || !owns(v0, v1, w2)) continue;
                V c = v2; // flat shading: the last vertex
                if (st.iip) {
                    c.r = w0 * v0.r + w1 * v1.r + w2 * v2.r;
                    c.g = w0 * v0.g + w1 * v1.g + w2 * v2.g;
                    c.b = w0 * v0.b + w1 * v1.b + w2 * v2.b;
                    c.a = w0 * v0.a + w1 * v1.a + w2 * v2.a;
                }
                c.z = static_cast<std::uint32_t>(std::clamp(
                    static_cast<double>(w0) * v0.z + static_cast<double>(w1) * v1.z + static_cast<double>(w2) * v2.z, 0.0,
                    4294967295.0));
                V t = c;
                t.s = w0 * v0.s + w1 * v1.s + w2 * v2.s;
                t.t = w0 * v0.t + w1 * v1.t + w2 * v2.t;
                t.q = w0 * v0.q + w1 * v1.q + w2 * v2.q;
                t.u = w0 * v0.u + w1 * v1.u + w2 * v2.u;
                t.v = w0 * v0.v + w1 * v1.v + w2 * v2.v;
                drawFragment(st, frag(x, y, c, t));
            }
        }
        break;
    }
    case PrimType::Point: {
        const V a = vert(p.vertices[0]);
        drawFragment(st, frag(static_cast<std::int32_t>(std::ceil(a.x)), static_cast<std::int32_t>(std::ceil(a.y)), a, a));
        break;
    }
    case PrimType::Line:
    case PrimType::LineStrip: {
        const V a = vert(p.vertices[0]), b = vert(p.vertices[1]);
        const float len = std::max(std::fabs(b.x - a.x), std::fabs(b.y - a.y));
        const int n = std::max(1, static_cast<int>(std::ceil(len)));
        for (int i = 0; i < n; ++i) { // last pixel excluded
            const float k = static_cast<float>(i) / static_cast<float>(n);
            V c = st.iip ? a : b;
            if (st.iip) {
                c.r = a.r + (b.r - a.r) * k; c.g = a.g + (b.g - a.g) * k;
                c.b = a.b + (b.b - a.b) * k; c.a = a.a + (b.a - a.a) * k;
            }
            c.z = static_cast<std::uint32_t>(a.z + (static_cast<double>(b.z) - a.z) * k);
            V t = c;
            t.s = a.s + (b.s - a.s) * k; t.t = a.t + (b.t - a.t) * k; t.q = a.q + (b.q - a.q) * k;
            t.u = a.u + (b.u - a.u) * k; t.v = a.v + (b.v - a.v) * k;
            drawFragment(st, frag(static_cast<std::int32_t>(std::floor(a.x + (b.x - a.x) * k + 0.5f)),
                                  static_cast<std::int32_t>(std::floor(a.y + (b.y - a.y) * k + 0.5f)), c, t));
        }
        break;
    }
    default: break;
    }
}

} // namespace p3fes::graphics
