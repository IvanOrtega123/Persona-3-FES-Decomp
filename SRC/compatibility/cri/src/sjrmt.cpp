#include "p3fes/cri/sjrmt.hpp"

#include <cstdio>
#include <cstring>

namespace p3fes::cri {

namespace {

std::uint32_t word(std::span<const std::uint8_t> b, std::size_t at)
{
    std::uint32_t v = 0;
    if (b.size() >= at + 4) std::memcpy(&v, b.data() + at, 4);
    return v;
}

void put32(std::span<std::uint8_t> b, std::size_t at, std::uint32_t v) { std::memcpy(b.data() + at, &v, 4); }

std::string hex(std::uint32_t v)
{
    char t[16];
    std::snprintf(t, sizeof t, "0x%08X", v);
    return t;
}

iop::RpcResult stop(std::string what) { return {iop::RpcStatus::Unimplemented, "cri sjrmt: " + std::move(what)}; }

} // namespace

Sjrmt::Slot* Sjrmt::slot(std::uint32_t handle)
{
    if (handle < kHandleBase || (handle - kHandleBase) % kHandleStride != 0) return nullptr;
    const auto i = (handle - kHandleBase) / kHandleStride;
    return i < kSlots ? &slots_[i] : nullptr;
}

Sjrmt::Sjrmt(DtxServer& dtx, StreamJoints& joints, std::function<void(const std::string&)> log)
    : dtx_(dtx), joints_(joints), log_(std::move(log))
{
    // 0x914C: +0 EE id, +4 IOP stream joint, +8 direction, +0xC EE object -> +0 handle (0 when
    // all 32 slots are used).
    dtx_.setUserFunction(0, [this](std::vector<std::uint8_t>& b) {
        const std::span<const std::uint8_t> in(b);
        const auto joint = word(in, 4);
        // Decision: the original stores any value and would call through it at the next exchange;
        // a handle naming no native joint stops here, where the cause is visible.
        if (!joints_.find(joint)) return stop("create for unknown IOP stream joint " + hex(joint));
        std::uint32_t handle = 0;
        for (unsigned i = 0; i < kSlots; ++i) {
            if (slots_[i].used) continue;
            slots_[i] = {true, 0, joint, word(in, 0), word(in, 8) == 1 ? 0u : 1u, word(in, 0xC)};
            handle = kHandleBase + i * kHandleStride;
            if (log_)
                log_("cri sjrmt: create on IOP joint " + hex(joint) + " lane " + std::to_string(slots_[i].lane) +
                     " -> " + hex(handle));
            break;
        }
        if (b.size() < 4) b.resize(4, 0);
        std::memcpy(b.data(), &handle, 4);
        return iop::RpcResult{};
    });
    // 0x920C: clears the slot's used flag through the handle, unchecked.
    dtx_.setUserFunction(1, [this](std::vector<std::uint8_t>& b) {
        auto* s = slot(word(b, 0));
        if (!s) return stop("destroy of unknown handle " + hex(word(b, 0)));
        s->used = false;
        return iop::RpcResult{};
    });
    // 0x9218: +0 handle, +4 u16 stored at slot +2.
    dtx_.setUserFunction(2, [this](std::vector<std::uint8_t>& b) {
        auto* s = slot(word(b, 0));
        if (!s) return stop("function 2 on unknown handle " + hex(word(b, 0)));
        s->tag = static_cast<std::uint16_t>(word(b, 4));
        return iop::RpcResult{};
    });
    // 0x9228: attach the exchange callbacks (0x8F60 receive, 0x900C send) to channel 0; the
    // buffer comes back unchanged.
    dtx_.setUserFunction(3, [this](std::vector<std::uint8_t>&) {
        attached_ = true;
        dtx_.attach(kChannel, {[this](std::span<const std::uint8_t> d) { return receive(d); },
                               [this](std::span<std::uint8_t> r) { return send(r); }});
        if (log_) log_("cri sjrmt: attached to DTX channel 0");
        return iop::RpcResult{};
    });
}

std::optional<std::string> Sjrmt::receive(std::span<const std::uint8_t> data)
{
    // 0x8F60: +0 entry count, 16-byte entries from +0x10: {flag byte (0 = valid), lane byte, u16,
    // slot handle, chunk address, chunk size}. Each valid chunk is put on lane 1 of the slot's
    // IOP stream joint.
    if (data.size() < 0x10) return "cri sjrmt: exchange buffer too small";
    const auto count = static_cast<std::int32_t>(word(data, 0));
    for (std::int32_t i = 0; i < count; ++i) {
        const std::size_t at = 0x10 + static_cast<std::size_t>(i) * 0x10;
        if (at + 0x10 > data.size()) return "cri sjrmt: entry count beyond the exchange buffer";
        if (data[at] != 0) continue;
        auto* s = slot(word(data, at + 4));
        if (!s) return "cri sjrmt: chunk returned for unknown handle " + hex(word(data, at + 4));
        auto* j = joints_.find(s->joint);
        if (!j) return "cri sjrmt: slot names no IOP stream joint " + hex(s->joint);
        if (auto err = j->putChunk(1, {word(data, at + 8), static_cast<std::int32_t>(word(data, at + 0xC))}))
            return err;
    }
    return std::nullopt;
}

std::optional<std::string> Sjrmt::send(std::span<std::uint8_t> reply)
{
    // 0x900C: for each used slot in order, take every chunk waiting on its lane (get chunk with
    // 0x7FFFFFFF bytes) until the lane is empty, at most 0x80 entries in all.
    if (reply.size() < 0x10) return "cri sjrmt: exchange buffer too small";
    std::uint32_t n = 0;
    for (auto& s : slots_) {
        if (!s.used) continue;
        auto* j = joints_.find(s.joint);
        if (!j) return "cri sjrmt: slot names no IOP stream joint " + hex(s.joint);
        while (n != kMaxEntries) {
            const std::size_t at = 0x10 + static_cast<std::size_t>(n) * 0x10;
            if (at + 0x10 > reply.size()) return "cri sjrmt: exchange buffer too small for the entries";
            Chunk c;
            if (auto err = j->getChunk(s.lane, 0x7FFFFFFF, c)) return err;
            reply[at] = 0;
            if (c.size == 0) break;
            reply[at + 1] = static_cast<std::uint8_t>(s.lane);
            std::memcpy(reply.data() + at + 2, &s.tag, 2);
            put32(reply, at + 4, s.eeObject);
            put32(reply, at + 8, c.address);
            put32(reply, at + 0xC, static_cast<std::uint32_t>(c.size));
            ++n;
        }
        if (n == kMaxEntries) break;
    }
    put32(reply, 0, n);
    return std::nullopt;
}

} // namespace p3fes::cri
