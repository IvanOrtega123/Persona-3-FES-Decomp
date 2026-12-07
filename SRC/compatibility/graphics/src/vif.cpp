#include "p3fes/graphics/vif.hpp"

#include <algorithm>
#include <cstdio>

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
        // FQC (28:24): PATH3 data waiting behind a mask fills the 16-quadword FIFO.
        const auto fqc = static_cast<std::uint32_t>(std::min<std::size_t>(held_.size(), 16u));
        return {(mode_ & 1u) | (m3p_ ? 2u : 0u) | (mode_ & 4u) | (ctrl_ & 8u) | (fqc << 24), 0};
    }
    default: return {0, 0}; // the rest: idle (Decision, see gif_unit.hpp)
    }
}

void GifUnit::receive(std::span<const runtime::U128> qwords)
{
    if (path3Masked()) held_.insert(held_.end(), qwords.begin(), qwords.end());
    else paths_[2].consume(qwords);
}

void GifUnit::releasePath3()
{
    if (path3Masked() || held_.empty()) return;
    const auto held = std::move(held_);
    held_.clear();
    paths_[2].consume(held);
}

void GifUnit::setPath3MaskedByVif(bool masked)
{
    m3p_ = masked;
    releasePath3();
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

void Vif1::reset()
{
    left_ = 0;
    pos_ = 0;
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
    case 0x00: v = 0; break; // STAT: idle, FIFO empty, no stall (Decision: everything runs at once)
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
    case 0x100: case 0x110: case 0x120: case 0x130: v = row_[(off - 0x100) / 0x10]; break;
    case 0x140: case 0x150: case 0x160: case 0x170: v = col_[(off - 0x140) / 0x10]; break;
    default: break; // TOPS, ITOP, TOP: no VU1 double buffering yet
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
    code_ = code;
    lastCode_ = code;
    pos_ = 0;
    left_ = vifDataWords(code, cycle_);
    const std::uint32_t cmd = (code >> 24) & 0x7Fu;
    const std::uint32_t imm = code & 0xFFFFu;
    if (code & 0x80000000u) skip("interrupt bit");
    if (cmd >= 0x60) {
        skip("UNPACK");
        return;
    }
    switch (cmd) {
    case 0x00: break;
    case 0x01: cycle_ = imm; break;
    case 0x02: ofst_ = imm & 0x3FFu; break;
    case 0x03: base_ = imm & 0x3FFu; break;
    case 0x04: itops_ = imm & 0x3FFu; break;
    case 0x05: mode_ = imm & 3u; break;
    case 0x06:
        mskPath3_ = (imm & 0x8000u) != 0;
        gif_.setPath3MaskedByVif(mskPath3_);
        break;
    case 0x07: mark_ = imm; break;
    case 0x10: case 0x11: case 0x13: break; // FLUSHE/FLUSH/FLUSHA: nothing is in flight
    case 0x14: skip("MSCAL"); break;
    case 0x15: skip("MSCALF"); break;
    case 0x17: skip("MSCNT"); break;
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
        for (unsigned b = 0; b < 4; ++b) micro_[(mpgAddr_ + b) & 0x3FFFu] = static_cast<std::uint8_t>(w >> (b * 8));
        mpgAddr_ = (mpgAddr_ + 4u) & 0x3FFFu;
        break;
    case 0x50: case 0x51:
        qw_[pos_ & 3u] = w;
        if ((pos_ & 3u) == 3u) {
            const runtime::U128 q{qw_[0] | (std::uint64_t{qw_[1]} << 32), qw_[2] | (std::uint64_t{qw_[3]} << 32)};
            gif_.path(2).consume(q);
        }
        break;
    default: break; // UNPACK data: skipped by size
    }
    ++pos_;
    --left_;
}

} // namespace p3fes::graphics
