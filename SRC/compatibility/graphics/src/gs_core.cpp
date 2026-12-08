#include "p3fes/graphics/gs_core.hpp"
#include "p3fes/graphics/gs_gpu.hpp"

#include "p3fes/graphics/gs_privileged.hpp"

#include <algorithm>
#include <cstdio>

namespace p3fes::graphics {
namespace {

std::uint32_t bits(std::uint64_t v, unsigned lo, unsigned count)
{
    return static_cast<std::uint32_t>((v >> lo) & ((std::uint64_t{1} << count) - 1u));
}

std::string hex(std::uint64_t v)
{
    char b[24];
    std::snprintf(b, sizeof b, "0x%llX", static_cast<unsigned long long>(v));
    return b;
}

unsigned verticesFor(PrimType t)
{
    switch (t) {
    case PrimType::Point: return 1;
    case PrimType::Line:
    case PrimType::LineStrip:
    case PrimType::Sprite: return 2;
    default: return 3;
    }
}

} // namespace

const char* gsreg::name(std::uint8_t a) noexcept
{
    switch (a) {
    case Prim: return "PRIM";
    case Rgbaq: return "RGBAQ";
    case St: return "ST";
    case Uv: return "UV";
    case Xyzf2: return "XYZF2";
    case Xyz2: return "XYZ2";
    case Tex0_1: return "TEX0_1";
    case Tex0_2: return "TEX0_2";
    case Clamp_1: return "CLAMP_1";
    case Clamp_2: return "CLAMP_2";
    case Fog: return "FOG";
    case Xyzf3: return "XYZF3";
    case Xyz3: return "XYZ3";
    case Tex1_1: return "TEX1_1";
    case Tex1_2: return "TEX1_2";
    case Tex2_1: return "TEX2_1";
    case Tex2_2: return "TEX2_2";
    case XyOffset_1: return "XYOFFSET_1";
    case XyOffset_2: return "XYOFFSET_2";
    case PrModeCont: return "PRMODECONT";
    case PrMode: return "PRMODE";
    case TexClut: return "TEXCLUT";
    case ScanMsk: return "SCANMSK";
    case MipTbp1_1: return "MIPTBP1_1";
    case MipTbp1_2: return "MIPTBP1_2";
    case MipTbp2_1: return "MIPTBP2_1";
    case MipTbp2_2: return "MIPTBP2_2";
    case Texa: return "TEXA";
    case FogCol: return "FOGCOL";
    case TexFlush: return "TEXFLUSH";
    case Scissor_1: return "SCISSOR_1";
    case Scissor_2: return "SCISSOR_2";
    case Alpha_1: return "ALPHA_1";
    case Alpha_2: return "ALPHA_2";
    case Dimx: return "DIMX";
    case Dthe: return "DTHE";
    case ColClamp: return "COLCLAMP";
    case Test_1: return "TEST_1";
    case Test_2: return "TEST_2";
    case Pabe: return "PABE";
    case Fba_1: return "FBA_1";
    case Fba_2: return "FBA_2";
    case Frame_1: return "FRAME_1";
    case Frame_2: return "FRAME_2";
    case Zbuf_1: return "ZBUF_1";
    case Zbuf_2: return "ZBUF_2";
    case BitBltBuf: return "BITBLTBUF";
    case TrxPos: return "TRXPOS";
    case TrxReg: return "TRXREG";
    case TrxDir: return "TRXDIR";
    case HwReg: return "HWREG";
    case Signal: return "SIGNAL";
    case Finish: return "FINISH";
    case Label: return "LABEL";
    default: return nullptr;
    }
}

void GsCore::note(std::string what)
{
    if (!unsupported_) unsupported_ = std::move(what);
}

void GsCore::noteDraw(const GsPrimitive& p)
{
    const unsigned ctx = (p.attributes >> 9) & 1u;
    const std::uint64_t frame = regs_[gsreg::Frame_1 + ctx], tex0 = regs_[gsreg::Tex0_1 + ctx];
    DrawGroup g;
    g.type = p.type;
    g.textured = ((p.attributes >> 4) & 1u) != 0;
    g.blended = ((p.attributes >> 6) & 1u) != 0;
    g.fbp = static_cast<std::uint32_t>(frame & 0x1FF) * 32u;
    g.fbw = static_cast<std::uint32_t>((frame >> 16) & 0x3F);
    g.fpsm = static_cast<std::uint32_t>((frame >> 24) & 0x3F);
    if (g.textured) {
        g.tbp = static_cast<std::uint32_t>(tex0 & 0x3FFF);
        g.tbw = static_cast<std::uint32_t>((tex0 >> 14) & 0x3F);
        g.tpsm = static_cast<std::uint32_t>((tex0 >> 20) & 0x3F);
    }
    const std::uint64_t key = static_cast<std::uint64_t>(g.type) | (std::uint64_t{g.textured} << 3) |
                              (std::uint64_t{g.blended} << 4) | (std::uint64_t{g.fbp >> 5} << 5) |
                              (std::uint64_t{g.fbw} << 14) | (std::uint64_t{g.fpsm} << 20) |
                              (std::uint64_t{g.tbp} << 26) | (std::uint64_t{g.tbw} << 40) |
                              (std::uint64_t{g.tpsm} << 46);
    auto [it, inserted] = draws_.try_emplace(key, g);
    ++it->second.primitives;
}

std::uint16_t GsCore::attributes() const noexcept
{
    const std::uint64_t src = (regs_[gsreg::PrModeCont] & 1u) ? regs_[gsreg::Prim] : regs_[gsreg::PrMode];
    return static_cast<std::uint16_t>(src & 0x7F8u);
}

void GsCore::writeRegister(std::uint8_t a, std::uint64_t v)
{
    if (gsreg::name(a) == nullptr) {
        // Observed (SLES-55354): A+D writes to 0x7F pad packets; no register there, no effect.
        if (a == 0x7F) return;
        note("GS register " + hex(a) + " (no such general register) written with " + hex(v));
        return;
    }
    if (a == gsreg::HwReg) {
        if (xfer_.active) hostWrite(v);
        return; // HWREG data without an active host -> local transfer is dropped (stated)
    }
    regs_[a] = v;
    switch (a) {
    case gsreg::Prim:
        queued_ = 0;
        break;
    case gsreg::Xyz2: queueVertex(v, false, true); break;
    case gsreg::Xyzf2: queueVertex(v, true, true); break;
    case gsreg::Xyz3: queueVertex(v, false, false); break;
    case gsreg::Xyzf3: queueVertex(v, true, false); break;
    case gsreg::TrxDir: startTransfer(bits(v, 0, 2)); break;
    case gsreg::Tex0_1:
    case gsreg::Tex0_2: loadClut(v); break;
    case gsreg::Signal:
        if (privileged_) privileged_->signal(bits(v, 0, 32), bits(v, 32, 32));
        break;
    case gsreg::Finish:
        // Drawing is complete as soon as it is submitted here (no deferred rendering yet).
        if (privileged_) privileged_->finish();
        break;
    case gsreg::Label:
        if (privileged_) privileged_->label(bits(v, 0, 32), bits(v, 32, 32));
        break;
    default: break;
    }
}

void GsCore::queueVertex(std::uint64_t xyz, bool fog, bool kick)
{
    const auto type = static_cast<PrimType>(regs_[gsreg::Prim] & 7u);
    if (type == PrimType::Reserved) {
        note("vertex queued with the reserved primitive type 7");
        return;
    }
    GsVertex vtx;
    vtx.rgbaq = regs_[gsreg::Rgbaq];
    vtx.st = regs_[gsreg::St];
    vtx.uv = regs_[gsreg::Uv];
    vtx.xyz = xyz;
    vtx.hasFog = fog;
    vtx.fog = static_cast<std::uint8_t>(fog ? (xyz >> 56) : (regs_[gsreg::Fog] >> 56));
    queue_[queued_++] = vtx;
    const unsigned need = verticesFor(type);
    if (queued_ < need) return;
    if (kick) {
        GsPrimitive p;
        p.type = type;
        p.attributes = attributes();
        p.vertices = queue_;
        p.vertexCount = need;
        ++primitives_;
        if (gpu_) {
            flushGpuUpload(); // pixels of a transfer still in progress come first
            gpuDraw(p);
        }
        noteDraw(p);
        if (primitiveListener_) primitiveListener_(p);
    }
    switch (type) {
    case PrimType::LineStrip:
        queue_[0] = queue_[1];
        queued_ = 1;
        break;
    case PrimType::TriangleStrip:
        queue_[0] = queue_[1];
        queue_[1] = queue_[2];
        queued_ = 2;
        break;
    case PrimType::TriangleFan: // the first vertex stays
        queue_[1] = queue_[2];
        queued_ = 2;
        break;
    default: queued_ = 0; break;
    }
}

void GsCore::startTransfer(std::uint32_t xdir)
{
    flushGpuUpload(); // an interrupted transfer keeps the pixels it received
    xfer_ = Transfer{};
    xferFirst_ = 0;
    const std::uint64_t blt = regs_[gsreg::BitBltBuf], pos = regs_[gsreg::TrxPos], size = regs_[gsreg::TrxReg];
    const std::uint32_t w = bits(size, 0, 12), h = bits(size, 32, 12);
    if (xdir == 3 || w == 0 || h == 0) return;
    if (xdir == 0) {
        const auto psm = psmFromField(bits(blt, 56, 6));
        if (!psm) {
            note("host -> local transfer with unknown DPSM " + hex(bits(blt, 56, 6)));
            return;
        }
        xfer_.active = true;
        xfer_.psm = *psm;
        xfer_.bp = bits(blt, 32, 14);
        xfer_.bw = bits(blt, 48, 6);
        xfer_.x0 = bits(pos, 32, 11);
        xfer_.y0 = bits(pos, 48, 11);
        xfer_.w = w;
        xfer_.h = h;
        const std::uint64_t key = (std::uint64_t{xfer_.bp} << 16) | (std::uint64_t{xfer_.bw} << 8) |
                                  static_cast<std::uint8_t>(*psm);
        auto [it, fresh] = uploads_.try_emplace(key);
        auto& t = it->second;
        const std::uint32_t x1 = xfer_.x0 + w, y1 = xfer_.y0 + h;
        if (fresh) {
            t = UploadTarget{xfer_.bp, xfer_.bw, *psm, xfer_.x0, xfer_.y0, x1, y1, 0};
        } else {
            t.x0 = std::min(t.x0, xfer_.x0);
            t.y0 = std::min(t.y0, xfer_.y0);
            t.x1 = std::max(t.x1, x1);
            t.y1 = std::max(t.y1, y1);
        }
        ++t.transfers;
    } else if (xdir == 1) {
        localToHost();
    } else {
        localToLocal();
    }
}

void GsCore::hostWrite(std::uint64_t data)
{
    const unsigned bpp = transferBits(xfer_.psm);
    // Pixels are packed little-endian, back to back (24-bit pixels cross 64-bit boundaries).
    for (unsigned n = 0; n < 16 && xfer_.active; ++n) {
        xfer_.pending |= ((data >> (n * 4u)) & 0xFu) << xfer_.pendingBits;
        xfer_.pendingBits += 4;
        if (xfer_.pendingBits < bpp) continue;
        if (gpu_)
            xferPixels_.push_back(static_cast<std::uint32_t>(xfer_.pending));
        else
            memory_.writePixel(xfer_.psm, xfer_.bp, xfer_.bw, xfer_.x0 + xfer_.x, xfer_.y0 + xfer_.y,
                               static_cast<std::uint32_t>(xfer_.pending));
        xfer_.pending = 0;
        xfer_.pendingBits = 0;
        if (++xfer_.x == xfer_.w) {
            xfer_.x = 0;
            if (++xfer_.y == xfer_.h) xfer_.active = false; // the rest of this word is dropped
        }
    }
    if (!xfer_.active) flushGpuUpload();
}

void GsCore::localToHost()
{
    const std::uint64_t blt = regs_[gsreg::BitBltBuf], pos = regs_[gsreg::TrxPos], size = regs_[gsreg::TrxReg];
    const auto psm = psmFromField(bits(blt, 24, 6));
    if (!psm) {
        note("local -> host transfer with unknown SPSM " + hex(bits(blt, 24, 6)));
        return;
    }
    const std::uint32_t bp = bits(blt, 0, 14), bw = bits(blt, 16, 6);
    const std::uint32_t sx = bits(pos, 0, 11), sy = bits(pos, 16, 11);
    const std::uint32_t w = bits(size, 0, 12), h = bits(size, 32, 12);
    const unsigned bpp = transferBits(*psm);
    if (gpu_) gpu_->download(memory_); // the backend holds the drawn pixels
    std::uint64_t word = 0;
    unsigned filled = 0;
    for (std::uint32_t y = 0; y < h; ++y) {
        for (std::uint32_t x = 0; x < w; ++x) {
            const std::uint64_t px = memory_.readPixel(*psm, bp, bw, sx + x, sy + y);
            for (unsigned b = 0; b < bpp; b += 4) {
                word |= ((px >> b) & 0xFu) << filled;
                filled += 4;
                if (filled == 64) {
                    hostOut_.push_back(word);
                    word = 0;
                    filled = 0;
                }
            }
        }
    }
    if (filled != 0) hostOut_.push_back(word); // last word padded with zero bits (Decision)
}

std::optional<std::uint64_t> GsCore::popHostRead()
{
    if (hostOut_.empty()) return std::nullopt;
    const std::uint64_t v = hostOut_.front();
    hostOut_.pop_front();
    return v;
}

void GsCore::localToLocal()
{
    const std::uint64_t blt = regs_[gsreg::BitBltBuf], pos = regs_[gsreg::TrxPos], size = regs_[gsreg::TrxReg];
    const auto spsm = psmFromField(bits(blt, 24, 6));
    const auto dpsm = psmFromField(bits(blt, 56, 6));
    if (!spsm || !dpsm) {
        note("local -> local transfer with an unknown PSM (SPSM " + hex(bits(blt, 24, 6)) + ", DPSM " +
             hex(bits(blt, 56, 6)) + ")");
        return;
    }
    if (transferBits(*spsm) != transferBits(*dpsm)) {
        note(std::string("local -> local transfer between pixel sizes ") + psmName(*spsm) + " -> " + psmName(*dpsm) +
             " (not implemented)");
        return;
    }
    const std::uint32_t sbp = bits(blt, 0, 14), sbw = bits(blt, 16, 6);
    const std::uint32_t dbp = bits(blt, 32, 14), dbw = bits(blt, 48, 6);
    const std::uint32_t sx = bits(pos, 0, 11), sy = bits(pos, 16, 11);
    const std::uint32_t dx = bits(pos, 32, 11), dy = bits(pos, 48, 11);
    const std::uint32_t dir = bits(pos, 59, 2);
    const std::uint32_t w = bits(size, 0, 12), h = bits(size, 32, 12);
    if (gpu_) {
        gpu_->copy(blt, pos, size);
        return;
    }
    // DIR: bit 0 runs bottom to top, bit 1 right to left (matters only when the areas overlap).
    for (std::uint32_t j = 0; j < h; ++j) {
        const std::uint32_t y = (dir & 1u) ? h - 1u - j : j;
        for (std::uint32_t i = 0; i < w; ++i) {
            const std::uint32_t x = (dir & 2u) ? w - 1u - i : i;
            memory_.writePixel(*dpsm, dbp, dbw, dx + x, dy + y, memory_.readPixel(*spsm, sbp, sbw, sx + x, sy + y));
        }
    }
}

// TEX0 CLD (GS User's Manual ch. 3, "CLUT buffer"): whether this TEX0 write loads the CLUT, and
// CBP0/CBP1 for the compare modes. The load itself (CSM1 layout, CSA) is the backend's.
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
    if (gpu_) gpu_->loadClut(*cpsm, cbp, t8, bits(tex0, 56, 5));
}

} // namespace p3fes::graphics
