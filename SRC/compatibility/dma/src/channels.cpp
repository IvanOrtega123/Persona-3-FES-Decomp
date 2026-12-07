#include "p3fes/dma/channels.hpp"

#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace p3fes::dma {
namespace {

constexpr std::uint32_t kStr = 0x100u;

std::string hex(std::uint64_t v)
{
    char b[24];
    std::snprintf(b, sizeof b, "0x%08llX", static_cast<unsigned long long>(v));
    return b;
}

const char* channelName(unsigned ch)
{
    switch (ch) {
    case ChVif1: return "dma-vif1";
    case ChGif: return "dma-gif";
    case ChFromSpr: return "dma-fromspr";
    case ChToSpr: return "dma-tospr";
    default: return "dma-channel";
    }
}

} // namespace

DmaChannel::DmaChannel(unsigned channel, runtime::GuestMemory& memory, Dmac& dmac, ChannelSink* sink)
    : ch_(channel), name_(channelName(channel)), mem_(memory), dmac_(dmac), sink_(sink)
{
    if (channel != ChVif1 && channel != ChGif && channel != ChFromSpr && channel != ChToSpr)
        throw std::invalid_argument("DmaChannel: transfers are implemented for VIF1, GIF, fromSPR and toSPR only");
}

void DmaChannel::note(std::string what)
{
    if (!unsupported_) unsupported_ = std::string(name_) + ": " + std::move(what);
}

runtime::U128 DmaChannel::read(const runtime::MmioAccess& a)
{
    std::uint32_t v = 0;
    switch (a.paddr & 0xF0u) {
    case 0x00: v = r_.chcr; break;
    case 0x10: v = r_.madr; break;
    case 0x20: v = r_.qwc; break;
    case 0x30: v = r_.tadr; break;
    case 0x40: v = r_.asr0; break;
    case 0x50: v = r_.asr1; break;
    case 0x80: v = r_.sadr; break;
    default: break;
    }
    return {static_cast<std::uint64_t>(v >> ((a.paddr & 3u) * 8u)), 0};
}

void DmaChannel::write(const runtime::MmioAccess& a, runtime::U128 value)
{
    if ((a.paddr & 0xFu) != 0 || a.size < 4) return; // partial writes: no observed use (as Dmac)
    const auto v = static_cast<std::uint32_t>(value.lo);
    switch (a.paddr & 0xF0u) {
    case 0x00:
        r_.chcr = v;
        if (v & kStr) run();
        break;
    case 0x10: r_.madr = v & ~0xFu; break;
    case 0x20: r_.qwc = v & 0xFFFFu; break;
    case 0x30: r_.tadr = v & ~0xFu; break;
    case 0x40: r_.asr0 = v & ~0xFu; break;
    case 0x50: r_.asr1 = v & ~0xFu; break;
    case 0x80: r_.sadr = v & 0x3FF0u; break;
    default: break;
    }
}

runtime::U128 DmaChannel::loadQword(std::uint32_t addr, bool& ok) const
{
    runtime::U128 q;
    const std::uint8_t* p = nullptr;
    if (addr & 0x80000000u) {
        p = mem_.scratchpad().data() + (addr & 0x3FF0u);
    } else if ((addr & ~0xFu) < runtime::kRdramSize) {
        p = mem_.rdram().data() + (addr & ~0xFu);
    } else {
        ok = false;
        return q;
    }
    std::memcpy(&q.lo, p, 8);
    std::memcpy(&q.hi, p + 8, 8);
    return q;
}

bool DmaChannel::moveData(std::uint32_t addr, std::uint32_t qwc)
{
    if (qwc == 0) return true;
    quadwords_ += qwc;
    if (ch_ == ChFromSpr) { // scratchpad (SADR) -> memory (MADR)
        for (std::uint32_t i = 0; i < qwc; ++i) {
            std::uint8_t* dst = nullptr;
            const std::uint32_t d = addr + i * 16u;
            if (d & 0x80000000u) dst = mem_.scratchpad().data() + (d & 0x3FF0u);
            else if ((d & ~0xFu) < runtime::kRdramSize) dst = mem_.rdram().data() + (d & ~0xFu);
            else {
                note("destination " + hex(d) + " is outside RAM");
                return false;
            }
            std::memmove(dst, mem_.scratchpad().data() + r_.sadr, 16);
            r_.sadr = (r_.sadr + 16u) & 0x3FF0u;
        }
        return true;
    }
    std::vector<runtime::U128> data;
    data.reserve(qwc);
    for (std::uint32_t i = 0; i < qwc; ++i) {
        bool ok = true;
        data.push_back(loadQword(addr + i * 16u, ok));
        if (!ok) {
            note("source " + hex(addr + i * 16u) + " is outside RAM");
            return false;
        }
    }
    if (ch_ == ChToSpr) {
        for (const auto& q : data) {
            std::uint8_t* dst = mem_.scratchpad().data() + r_.sadr;
            std::memcpy(dst, &q.lo, 8);
            std::memcpy(dst + 8, &q.hi, 8);
            r_.sadr = (r_.sadr + 16u) & 0x3FF0u;
        }
    } else if (sink_ != nullptr) {
        sink_->receive(data);
    } else {
        note("no receiver connected; data dropped");
    }
    return true;
}

void DmaChannel::run()
{
    ++transfers_;
    const std::uint32_t mod = (r_.chcr >> 2) & 3u;
    const bool tte = (r_.chcr & 0x40u) != 0, tie = (r_.chcr & 0x80u) != 0;
    auto finish = [this] {
        r_.chcr &= ~kStr;
        dmac_.complete(ch_);
    };

    if (mod == 0) {
        moveData(r_.madr, r_.qwc);
        r_.madr += r_.qwc * 16u;
        r_.qwc = 0;
        finish();
        return;
    }
    if (mod != 1 || ch_ == ChFromSpr) {
        note(mod == 2 ? "interleave mode is not implemented" : "chain mode " + std::to_string(mod) + " is not implemented here");
        finish();
        return;
    }
    if (tte && ch_ != ChVif1) {
        note("TTE on this channel is not implemented");
        finish();
        return;
    }

    // Source chain. A transfer started with QWC > 0 first moves that data (a chain resumed after an
    // IRQ tag); it then ends if the last tag (CHCR.TAG) was refe/end or had IRQ with TIE.
    if (r_.qwc != 0) {
        moveData(r_.madr, r_.qwc);
        r_.madr += r_.qwc * 16u;
        r_.qwc = 0;
        const std::uint32_t lastId = (r_.chcr >> 28) & 7u;
        if (lastId == 0 || lastId == 7 || ((r_.chcr >> 31) && tie)) {
            finish();
            return;
        }
    }

    for (unsigned guard = 0; guard < 1'000'000; ++guard) {
        bool ok = true;
        const runtime::U128 tagQ = loadQword(r_.tadr, ok);
        if (!ok) {
            note("DMAtag address " + hex(r_.tadr) + " is outside RAM");
            break;
        }
        const std::uint64_t tag = tagQ.lo;
        const auto qwc = static_cast<std::uint32_t>(tag & 0xFFFFu);
        const auto id = static_cast<std::uint32_t>((tag >> 28) & 7u);
        const bool irq = (tag >> 31) & 1u;
        const auto addr = static_cast<std::uint32_t>(tag >> 32) & ~0xFu;
        r_.chcr = (r_.chcr & 0xFFFFu) | (static_cast<std::uint32_t>(tag) & 0xFFFF0000u);
        if (tte && sink_ != nullptr) sink_->receiveTag(tagQ.hi);

        const std::uint32_t follow = r_.tadr + 16u; // data right after the tag
        bool end = false;
        std::uint32_t asp = (r_.chcr >> 4) & 3u;
        switch (id) {
        case 0: r_.madr = addr; r_.tadr = follow; end = true; break;                     // refe
        case 1: r_.madr = follow; r_.tadr = follow + qwc * 16u; break;                   // cnt
        case 2: r_.madr = follow; r_.tadr = addr; break;                                  // next
        case 3: case 4: r_.madr = addr; r_.tadr = follow; break;                          // ref, refs
        case 5:                                                                            // call
            r_.madr = follow;
            if (asp >= 2) {
                note("call tag with the address stack full (ASP 2)");
                end = true;
                break;
            }
            (asp == 0 ? r_.asr0 : r_.asr1) = follow + qwc * 16u;
            ++asp;
            r_.tadr = addr;
            break;
        case 6:                                                                            // ret
            r_.madr = follow;
            if (asp == 0) {
                end = true;
            } else {
                --asp;
                r_.tadr = asp == 0 ? r_.asr0 : r_.asr1;
            }
            break;
        default: r_.madr = follow; end = true; break;                                     // end
        }
        r_.chcr = (r_.chcr & ~0x30u) | (asp << 4);
        r_.qwc = qwc;
        if (!moveData(r_.madr, qwc)) break;
        r_.madr += qwc * 16u;
        r_.qwc = 0;
        if (end || (irq && tie)) break;
        if (guard == 999'999) note("chain longer than 1000000 tags (loop?)");
    }
    finish();
}

} // namespace p3fes::dma
