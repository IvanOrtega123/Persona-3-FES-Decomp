#include "p3fes/cri/dtx.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace p3fes::cri {

namespace {

std::string hex(std::uint32_t v)
{
    char b[16];
    std::snprintf(b, sizeof b, "0x%X", v);
    return b;
}

std::uint32_t rd32(const std::vector<std::uint8_t>& b, std::size_t at)
{
    std::uint32_t v = 0;
    std::memcpy(&v, b.data() + at, 4);
    return v;
}

void wr32(std::vector<std::uint8_t>& b, std::size_t at, std::uint32_t v) { std::memcpy(b.data() + at, &v, 4); }

} // namespace

DtxServer::DtxServer(iop::Sif& sif, runtime::GuestMemory& ee, std::function<void(const std::string&)> log)
    : sif_(sif), ee_(ee), log_(std::move(log))
{
}

void DtxServer::log(const std::string& line) const
{
    if (log_) log_(line);
}

void DtxServer::setUserFunction(unsigned n, UserFunction fn)
{
    if (n < user_.size()) user_[n] = std::move(fn);
}

void DtxServer::attach(unsigned channel, DtxChannelHandler handler)
{
    if (channel < kChannels) handlers_[channel] = std::move(handler);
}

std::uint32_t DtxServer::create(std::uint32_t id, std::uint32_t eeBuf, std::uint32_t iopBuf, std::uint32_t size)
{
    // CRI_ADXI 0x09D0: EE buffer 64-aligned, IOP buffer 32-aligned, size 64-aligned, id < 16 and
    // free; otherwise it prints an error and returns 0. It clears the IOP buffer and starts out
    // waiting for the EE's first transfer.
    if ((eeBuf & 0x3F) || (iopBuf & 0x1F) || (size & 0x3F) || id >= kChannels || size < kTrailer) return 0;
    auto& ram = sif_.iopRam();
    const std::uint32_t at = iopBuf & (iop::kIopRamSize - 1);
    if (size > ram.size() - at) return 0;
    Channel& c = channels_[id];
    if (c.active) return 0;
    c = Channel{true, eeBuf, at, size, 0, true, 0};
    std::fill_n(ram.begin() + at, size, std::uint8_t{0});
    log("cri dtx: channel " + std::to_string(id) + " created, EE " + hex(eeBuf) + ", IOP " + hex(iopBuf) +
        ", size " + hex(size));
    return kHandleBase + id * kHandleStride;
}

iop::RpcResult DtxServer::call(runtime::GuestMemory& ee, const iop::RpcCall& call)
{
    std::vector<std::uint8_t> buf(std::max(call.sendSize, call.recvSize), 0);
    if (call.sendSize) ee.readBytes(call.sendAddr, std::span<std::uint8_t>(buf.data(), call.sendSize));
    auto reply = [&]() {
        if (call.recvAddr && call.recvSize)
            ee.writeBytes(call.recvAddr, std::span<const std::uint8_t>(buf.data(), call.recvSize));
        return iop::RpcResult{};
    };
    if (call.function == 2) { // create: {id, EE buffer, IOP buffer, size} -> handle (0 = failed)
        if (buf.size() < 16) return {iop::RpcStatus::Unimplemented, "cri dtx: create with short arguments"};
        wr32(buf, 0, create(rd32(buf, 0), rd32(buf, 4), rd32(buf, 8), rd32(buf, 12)));
        return reply();
    }
    if (call.function == 3) { // destroy: {handle}
        if (buf.size() < 4) return {iop::RpcStatus::Unimplemented, "cri dtx: destroy with short arguments"};
        const std::uint32_t h = rd32(buf, 0);
        const std::uint32_t id = (h - kHandleBase) / kHandleStride;
        if (h < kHandleBase || (h - kHandleBase) % kHandleStride || id >= kChannels)
            return {iop::RpcStatus::Unimplemented, "cri dtx: destroy of unknown handle " + hex(h)};
        channels_[id] = Channel{};
        return reply();
    }
    if (call.function >= 0x400 && call.function < 0x440) {
        // CRI_ADXI 0x0720: unregistered functions return the buffer unchanged.
        const unsigned n = call.function - 0x400;
        if (!user_[n]) return {iop::RpcStatus::Unimplemented, "cri dtx: IOP function " + hex(n) + " not replaced"};
        auto r = user_[n](buf);
        if (r.status != iop::RpcStatus::Done) return r;
        return reply();
    }
    // CRI_ADXI 0x0720 returns the buffer for any other function number.
    return {iop::RpcStatus::Unimplemented, "cri dtx: unknown function " + hex(call.function)};
}

std::optional<std::string> DtxServer::onIopData(std::uint32_t iopDst, std::uint32_t size)
{
    for (unsigned id = 0; id < kChannels; ++id) {
        Channel& c = channels_[id];
        if (!c.active || iopDst != c.iopBuf) continue;
        if (size != c.size) return "cri dtx: channel " + std::to_string(id) + " got " + hex(size) + " bytes, expects " + hex(c.size);
        auto& ram = sif_.iopRam();
        const std::uint32_t tail = c.iopBuf + c.size - kTrailer + kSequenceOffset;
        std::uint32_t eeSeq = 0;
        std::memcpy(&eeSeq, ram.data() + tail, 4);
        // CRI_ADXI 0x0B24: a waiting channel takes data whose sequence is newer than its own.
        if (!c.waiting || static_cast<std::int32_t>(c.sequence) >= static_cast<std::int32_t>(eeSeq)) return std::nullopt;
        const DtxChannelHandler& h = handlers_[id];
        if (!h.receive || !h.send) return "cri dtx: no native IOP handler for channel " + std::to_string(id);
        const std::span<std::uint8_t> data(ram.data() + c.iopBuf, c.size - kTrailer);
        if (auto err = h.receive(data)) return err;
        c.sequence = eeSeq;
        c.waiting = false;
        // Then it fills its buffer, bumps the sequence and DMAs the buffer back to the EE.
        // Decision: done at once rather than on the IOP's next service pass (docs).
        if (auto err = h.send(data)) return err;
        ++c.sequence;
        std::memcpy(ram.data() + tail, &c.sequence, 4);
        ee_.writeBytes(c.eeBuf, std::span<const std::uint8_t>(ram.data() + c.iopBuf, c.size));
        c.waiting = true;
        ++c.exchanges;
        return std::nullopt;
    }
    return std::nullopt;
}

} // namespace p3fes::cri
