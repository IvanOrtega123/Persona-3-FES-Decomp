#include "p3fes/graphics/vif.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace p3fes::graphics {
namespace {

std::string hex(std::uint32_t v)
{
    char b[16];
    std::snprintf(b, sizeof b, "0x%08X", v);
    return b;
}

} // namespace

// ---------------------------------------------------------------- GIF unit

runtime::U128 GifUnit::read(const runtime::MmioAccess& a)
{
    switch (a.paddr & 0xF0u) {
    case 0x00: return {ctrl_ & 0x8u, 0};
    case 0x10: return {mode_, 0};
    case 0x20: // GIF_STAT
    {
        runPath3(); // the EE polling GIF_STAT lets a running PATH3 finish
        // FQC (28:24): PATH3 data waiting behind a mask fills the 16-quadword FIFO.
        const auto fqc = static_cast<std::uint32_t>(std::min<std::size_t>(held_.size(), 16u));
        return {(mode_ & 1u) | (m3p_ ? 2u : 0u) | (mode_ & 4u) | (ctrl_ & 8u) | (fqc << 24), 0};
    }
    default: return {0, 0}; // the rest: idle (Decision, see gif_unit.hpp)
    }
}

void GifUnit::receive(std::span<const runtime::U128> qwords)
{
    if (path3Masked()) {
        std::size_t n = 0;
        // A packet the mask caught in the middle is finished first (the mask applies at its end).
        if (finishPacket_ && held_.empty()) {
            while (n < qwords.size()) {
                paths_[2].consume(qwords[n++]);
                if (paths_[2].packetEnded()) {
                    finishPacket_ = false;
                    break;
                }
            }
        }
        held_.insert(held_.end(), qwords.begin() + static_cast<std::ptrdiff_t>(n), qwords.end());
        return;
    }
    runPath3();
    paths_[2].consume(qwords);
}

void GifUnit::releasePath3()
{
    running_ = false;
    if (path3Masked() || held_.empty()) return;
    const auto held = std::move(held_);
    held_.clear();
    paths_[2].consume(held);
}

void GifUnit::releaseOnePacket()
{
    std::size_t n = 0;
    while (n < held_.size()) {
        paths_[2].consume(held_[n++]);
        if (paths_[2].packetEnded()) break;
    }
    finishPacket_ = !paths_[2].packetEnded();
    held_.erase(held_.begin(), held_.begin() + static_cast<std::ptrdiff_t>(n));
}

void GifUnit::runPath3()
{
    if (running_) releasePath3();
}

void GifUnit::setPath3MaskedByVif(bool masked)
{
    if (masked) {
        if (running_ && !m3p_) releaseOnePacket();
        running_ = false;
        m3p_ = true;
        return;
    }
    m3p_ = false;
    running_ = !path3Masked() && !held_.empty();
}

void GifUnit::write(const runtime::MmioAccess& a, runtime::U128 value)
{
    const auto v = static_cast<std::uint32_t>(value.lo);
    switch (a.paddr & 0xF0u) {
    case 0x00:
        ctrl_ = v;
        if (v & 1u) {
            for (auto& p : paths_) p.reset();
            held_.clear();
            running_ = finishPacket_ = false;
        }
        if ((v & 8u) && !unsupported_) unsupported_ = "GIF_CTRL.PSE (pause) set; transfers are not paused";
        break;
    case 0x10:
        mode_ = v & 5u; // M3R, IMT
        releasePath3();
        break;
    default: break;
    }
}

// ---------------------------------------------------------------- VIF1

std::uint32_t vifDataWords(std::uint32_t code, std::uint32_t cycle) noexcept
{
    const std::uint32_t cmd = (code >> 24) & 0x7Fu;
    const std::uint32_t imm = code & 0xFFFFu;
    std::uint32_t num = (code >> 16) & 0xFFu;
    if (cmd >= 0x60) { // UNPACK
        if (num == 0) num = 256;
        const std::uint32_t vn = (cmd >> 2) & 3u, vl = cmd & 3u;
        const std::uint32_t bitsPerVector = (32u >> vl) * (vn + 1u);
        const std::uint32_t cl = cycle & 0xFFu, wl = (cycle >> 8) & 0xFFu;
        std::uint32_t n = num;
        if (wl > cl && wl != 0) n = cl * (num / wl) + std::min(num % wl, cl); // filling write
        return (n * bitsPerVector + 31u) / 32u;
    }
    switch (cmd) {
    case 0x20: return 1;
    case 0x30: case 0x31: return 4;
    case 0x4A: return (num == 0 ? 256u : num) * 2u;
    case 0x50: case 0x51: return (imm == 0 ? 65536u : imm) * 4u;
    default: return 0;
    }
}

Vif1::Vif1(GifUnit& gif) : gif_(gif)
{
    vu1_.setXgkick([this](std::uint32_t address) { xgkick(address); });
    vu1_.setTopSource([this] { return top_; }, [this] { return itop_; });
}

void Vif1::reset()
{
    left_ = 0;
    pos_ = 0;
    upLen_ = 0;
}

void Vif1::skip(const std::string& what)
{
    ++skipped_[what];
    if (!unsupported_) unsupported_ = "VIF1: " + what + " is not carried out (first VIFcode " + hex(code_) + ")";
}

runtime::U128 Vif1::read(const runtime::MmioAccess& a)
{
    const std::uint32_t off = a.paddr - kVif1RegBase;
    std::uint32_t v = 0;
    switch (off & ~0xFu) {
    case 0x00: v = dbf_ ? 0x80u : 0u; break; // STAT: idle, FIFO empty, no stall; DBF 7
    case 0x20: v = err_; break;
    case 0x30: v = mark_; break;
    case 0x40: v = cycle_; break;
    case 0x50: v = mode_; break;
    case 0x60: v = 0; break; // NUM: nothing pending
    case 0x70: v = mask_; break;
    case 0x80: v = lastCode_; break;
    case 0x90: v = itops_; break;
    case 0xA0: v = base_; break;
    case 0xB0: v = ofst_; break;
    case 0xC0: v = tops_; break;
    case 0xD0: v = itop_; break;
    case 0xE0: v = top_; break;
    case 0x100: case 0x110: case 0x120: case 0x130: v = row_[(off - 0x100) / 0x10]; break;
    case 0x140: case 0x150: case 0x160: case 0x170: v = col_[(off - 0x140) / 0x10]; break;
    default: break;
    }
    return {v, 0};
}

void Vif1::write(const runtime::MmioAccess& a, runtime::U128 value)
{
    const std::uint32_t off = (a.paddr - kVif1RegBase) & ~0xFu;
    const auto v = static_cast<std::uint32_t>(value.lo);
    if (off == 0x10) { // FBRST: RST bit 0 resets the VIF; FBK/STP/STC have nothing to act on here
        if (v & 1u) reset();
    } else if (off == 0x20) {
        err_ = v & 7u;
    } else if (off == 0x30) {
        mark_ = v & 0xFFFFu;
    }
}

void Vif1::Fifo::write(const runtime::MmioAccess& a, runtime::U128 value)
{
    if (a.size == 16) vif_.receive(std::span<const runtime::U128>(&value, 1));
}

void Vif1::receive(std::span<const runtime::U128> qwords)
{
    for (const auto& q : qwords) {
        word(static_cast<std::uint32_t>(q.lo));
        word(static_cast<std::uint32_t>(q.lo >> 32));
        word(static_cast<std::uint32_t>(q.hi));
        word(static_cast<std::uint32_t>(q.hi >> 32));
    }
}

void Vif1::receiveTag(std::uint64_t upper)
{
    word(static_cast<std::uint32_t>(upper));
    word(static_cast<std::uint32_t>(upper >> 32));
}

void Vif1::start(std::uint32_t code)
{
    // Every VIFcode but NOP and MSKPATH3 lets PATH3 run (gif_unit.hpp).
    if (const std::uint32_t c = (code >> 24) & 0x7Fu; c != 0x00 && c != 0x06) gif_.runPath3();
    code_ = code;
    lastCode_ = code;
    pos_ = 0;
    left_ = vifDataWords(code, cycle_);
    const std::uint32_t cmd = (code >> 24) & 0x7Fu;
    const std::uint32_t imm = code & 0xFFFFu;
    if (code & 0x80000000u) skip("interrupt bit");
    if (cmd >= 0x60) {
        std::uint32_t num = (code >> 16) & 0xFFu;
        upNum_ = num == 0 ? 256u : num;
        upDone_ = 0;
        upLen_ = 0;
        upAddr_ = (imm & 0x3FFu) + ((imm & 0x8000u) ? tops_ : 0u);
        upUsn_ = (imm & 0x4000u) != 0;
        upMask_ = (cmd & 0x10u) != 0;
        upBits_ = cmd & 0xFu; // vn 3:2, vl 1:0
        if ((upBits_ & 3u) == 3u && upBits_ != 0xFu) skip("UNPACK with vl = 3 (only V4-5 is defined)");
        ++unpacks_;
        // Fill cycles before any data cannot happen (the first cycle of a block reads data), so
        // nothing is written until data arrives.
        return;
    }
    switch (cmd) {
    case 0x00: break;
    case 0x01: cycle_ = imm; break;
    case 0x02: // OFFSET also resets the double buffer: DBF = 0, TOPS = BASE
        ofst_ = imm & 0x3FFu;
        dbf_ = false;
        tops_ = base_;
        break;
    case 0x03: base_ = imm & 0x3FFu; break;
    case 0x04: itops_ = imm & 0x3FFu; break;
    case 0x05: mode_ = imm & 3u; break;
    case 0x06:
        mskPath3_ = (imm & 0x8000u) != 0;
        gif_.setPath3MaskedByVif(mskPath3_);
        break;
    case 0x07: mark_ = imm; break;
    case 0x10: case 0x11: case 0x13: break; // FLUSHE/FLUSH/FLUSHA: nothing is in flight
    case 0x14: case 0x15: startProgram((imm * 8u) & 0x3FFFu); break; // MSCAL, MSCALF
    case 0x17: startProgram(vu1_.tpc()); break;                         // MSCNT
    case 0x20: case 0x30: case 0x31: break;
    case 0x4A: mpgAddr_ = (imm * 8u) & 0x3FFFu; break;
    case 0x50: case 0x51: break;
    default: skip("unknown VIFcode " + hex(code)); break;
    }
}

void Vif1::word(std::uint32_t w)
{
    if (left_ == 0) {
        start(w);
        return;
    }
    const std::uint32_t cmd = (code_ >> 24) & 0x7Fu;
    switch (cmd) {
    case 0x20: mask_ = w; break;
    case 0x30: row_[pos_] = w; break;
    case 0x31: col_[pos_] = w; break;
    case 0x4A:
        for (unsigned b = 0; b < 4; ++b) vu1_.micro()[(mpgAddr_ + b) & 0x3FFFu] = static_cast<std::uint8_t>(w >> (b * 8));
        mpgAddr_ = (mpgAddr_ + 4u) & 0x3FFFu;
        break;
    case 0x50: case 0x51:
        qw_[pos_ & 3u] = w;
        if ((pos_ & 3u) == 3u) {
            const runtime::U128 q{qw_[0] | (std::uint64_t{qw_[1]} << 32), qw_[2] | (std::uint64_t{qw_[3]} << 32)};
            gif_.path(2).consume(q);
        }
        break;
    default:
        if (cmd >= 0x60) unpackWord(w);
        break;
    }
    ++pos_;
    --left_;
}

void Vif1::startProgram(std::uint32_t pc)
{
    // TOP = TOPS, ITOP = ITOPS; DBF flips and TOPS moves to the other buffer.
    top_ = tops_;
    itop_ = itops_;
    dbf_ = !dbf_;
    tops_ = (base_ + (dbf_ ? ofst_ : 0u)) & 0x3FFu;
    vu1_.run(pc);
}

void Vif1::xgkick(std::uint32_t address)
{
    ++kicks_;
    auto& path = gif_.path(1);
    const auto& mem = vu1_.data();
    for (std::uint32_t n = 0; n < 1024u; ++n) {
        runtime::U128 q;
        std::memcpy(&q, mem.data() + ((address + n * 16u) & 0x3FF0u), 16);
        path.consume(q);
        if (path.packetEnded()) return;
    }
    skip("XGKICK packet longer than VU1 data memory");
}

bool Vif1::unpackCycleHasData() const noexcept
{
    const std::uint32_t cl = cycle_ & 0xFFu, wl = (cycle_ >> 8) & 0xFFu;
    if (wl <= cl || wl == 0) return true;
    return (upDone_ % wl) < cl;
}

void Vif1::unpackWord(std::uint32_t w)
{
    if (upDone_ >= upNum_) return; // padding after the last vector
    const unsigned vn = (upBits_ >> 2) & 3u, vl = upBits_ & 3u;
    const unsigned bytes = (upBits_ == 0xFu) ? 2u : (4u >> vl) * (vn + 1u);
    for (unsigned b = 0; b < 4; ++b) upBuf_[upLen_++] = static_cast<std::uint8_t>(w >> (b * 8));
    while (upDone_ < upNum_ && upLen_ >= bytes) {
        unpackWrite(upBuf_.data());
        std::memmove(upBuf_.data(), upBuf_.data() + bytes, upLen_ - bytes);
        upLen_ -= bytes;
        // Filling write: the cycles after the CL data cycles write without reading data.
        while (upDone_ < upNum_ && !unpackCycleHasData()) unpackWrite(nullptr);
    }
}

void Vif1::unpackWrite(const std::uint8_t* bytes)
{
    const std::uint32_t cl = cycle_ & 0xFFu, wl = std::max<std::uint32_t>((cycle_ >> 8) & 0xFFu, 1u);
    const std::uint32_t j = upDone_++;
    const std::uint32_t qaddr = (wl <= cl) ? upAddr_ + (j / wl) * cl + (j % wl) : upAddr_ + j;
    const unsigned c = std::min<std::uint32_t>(j % wl, 3u);
    const unsigned vn = (upBits_ >> 2) & 3u, vl = upBits_ & 3u;

    std::array<std::uint32_t, 4> v{};
    if (bytes) {
        if (upBits_ == 0xFu) { // V4-5: RGBA 5:5:5:1
            const std::uint32_t h = bytes[0] | (std::uint32_t{bytes[1]} << 8);
            v = {(h & 0x1Fu) << 3, ((h >> 5) & 0x1Fu) << 3, ((h >> 10) & 0x1Fu) << 3, ((h >> 15) & 1u) << 7};
        } else {
            std::array<std::uint32_t, 4> e{};
            for (unsigned k = 0; k <= vn; ++k) {
                const std::uint8_t* p = bytes + k * (4u >> vl);
                if (vl == 0) e[k] = p[0] | (std::uint32_t{p[1]} << 8) | (std::uint32_t{p[2]} << 16) | (std::uint32_t{p[3]} << 24);
                else if (vl == 1) {
                    const std::uint32_t h = p[0] | (std::uint32_t{p[1]} << 8);
                    e[k] = upUsn_ ? h : static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(h)));
                } else {
                    e[k] = upUsn_ ? p[0] : static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(p[0])));
                }
            }
            switch (vn) {
            case 0: v = {e[0], e[0], e[0], e[0]}; break;
            case 1: v = {e[0], e[1], e[0], e[1]}; break; // z, w undefined: Decision (header)
            case 2: v = {e[0], e[1], e[2], 0}; break;    // w undefined: Decision
            default: v = e; break;
            }
        }
    }

    std::uint8_t* dst = vu1_.data().data() + (qaddr & 0x3FFu) * 16u;
    for (unsigned l = 0; l < 4; ++l) {
        unsigned m = upMask_ ? (mask_ >> (c * 8u + l * 2u)) & 3u : 0u;
        if (!bytes && m == 0) m = 1; // no data on a fill cycle: ROW (Decision)
        std::uint32_t out = 0;
        switch (m) {
        case 0:
            out = v[l];
            if (mode_ == 1) out += row_[l];
            else if (mode_ == 2) out = row_[l] = row_[l] + v[l];
            break;
        case 1: out = row_[l]; break;
        case 2: out = col_[c]; break;
        default: continue; // write-protected
        }
        std::memcpy(dst + l * 4u, &out, 4);
    }
}

} // namespace p3fes::graphics
