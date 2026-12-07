#include "p3fes/iop/sif.hpp"

#include <cstdio>
#include <cstring>

namespace p3fes::iop {
namespace {

constexpr std::uint32_t kEeRamMask = runtime::kRdramSize - 1;

std::string hex(std::uint32_t v)
{
    char b[16];
    std::snprintf(b, sizeof b, "0x%08X", v);
    return b;
}

void put32(std::vector<std::uint8_t>& p, std::size_t off, std::uint32_t v)
{
    for (int i = 0; i < 4; ++i) p[off + i] = static_cast<std::uint8_t>(v >> (8 * i));
}

// The SIF registers as the EE sees them (ps2tek "SIF registers"): MSCOM is written by the EE,
// SMCOM read; MSFLG bits are set by EE writes; SMFLG bits are cleared by EE writes.
class SifRegisters final : public runtime::MmioDevice {
public:
    explicit SifRegisters(Sif& sif) : sif_(sif) {}
    [[nodiscard]] const char* name() const noexcept override { return "sif-regs"; }
    runtime::U128 read(const runtime::MmioAccess& a) override
    {
        std::uint32_t v = 0;
        switch (a.paddr & ~0xFu) {
        case 0x1000F200u: v = sif_.mscom; break;
        case 0x1000F210u: v = sif_.smcom; break;
        case 0x1000F220u: v = sif_.msflg; break;
        case 0x1000F230u: v = sif_.smflg; break;
        case 0x1000F240u: v = sif_.ctrl; break;
        case 0x1000F260u: v = sif_.bd6; break;
        default: break;
        }
        return {static_cast<std::uint64_t>(v >> ((a.paddr & 3u) * 8u)), 0};
    }
    void write(const runtime::MmioAccess& a, runtime::U128 value) override
    {
        const auto v = static_cast<std::uint32_t>(value.lo << ((a.paddr & 3u) * 8u));
        switch (a.paddr & ~0xFu) {
        case 0x1000F200u: sif_.mscom = v; break;
        case 0x1000F220u: sif_.msflg |= v; break;
        case 0x1000F230u: sif_.smflg &= ~v; break;
        case 0x1000F240u: sif_.ctrl = v; break;
        case 0x1000F260u: sif_.bd6 = v; break;
        default: break; // SMCOM is read-only from the EE
        }
    }

private:
    Sif& sif_;
};

} // namespace

Sif::Sif(runtime::GuestMemory& memory, dma::Dmac& dmac, SifConfig config)
    : memory_(memory), dmac_(dmac), config_(std::move(config)), iopRam_(kIopRamSize, 0)
{
}

void Sif::install()
{
    memory_.mapMmio(0x1000F200u, 0x70u, std::make_shared<SifRegisters>(*this));
}

void Sif::registerServer(std::uint32_t serverId, std::shared_ptr<RpcServer> server)
{
    servers_[serverId] = std::move(server);
}

void Sif::log(const std::string& line) const
{
    if (config_.log) config_.log(line);
}

void Sif::block(const std::string& why)
{
    if (!blocked_) {
        blocked_ = why;
        log("blocked: " + why);
    }
}

std::uint32_t Sif::setDma(std::uint32_t transfers, std::uint32_t count)
{
    if (count == 0) count = 1; // observed by the Play! emulator: the kernel always sends one
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t t = transfers + i * 16;
        receive(memory_.load32(t) & kEeRamMask, memory_.load32(t + 4), memory_.load32(t + 8));
    }
    return nextDmaId_++;
}

std::int32_t Sif::dmaStat(std::uint32_t)
{
    return -1; // transfers complete immediately in this HLE (negative = finished)
}

void Sif::setDChain(bool inInterrupt)
{
    // Called by the EE's SIF0 interrupt handler once it has consumed a packet.
    if (inInterrupt) eeReady_ = true;
}

std::uint32_t Sif::getReg(std::uint32_t reg)
{
    switch (reg) {
    case 1: return mscom;
    case 2: return smcom;
    case 3: return msflg;
    case 4: return smflg;
    case 0x80000000u:
    case 0x80000001u:
    case 0x80000002u: return sysreg_[reg - 0x80000000u];
    default:
        log("SifGetReg(" + hex(reg) + "): unknown register, returning 0");
        return 0;
    }
}

void Sif::setReg(std::uint32_t reg, std::uint32_t value)
{
    switch (reg) {
    case 1: mscom = value; break;
    case 3: msflg |= value; break;
    case 4: smflg &= ~value; break;
    case 0x80000000u:
    case 0x80000001u:
    case 0x80000002u: sysreg_[reg - 0x80000000u] = value; break; // EE-side bookkeeping, no IOP effect
    default: log("SifSetReg(" + hex(reg) + ", " + hex(value) + "): unknown register ignored"); break;
    }
}

void Sif::stopDma()
{
    // SIF1 transfers complete inside setDma in this HLE, so none is ever in flight. Packets the
    // IOP side already queued for the EE stay queued, as they would in IOP memory.
    log("SifStopDma");
}

void Sif::receive(std::uint32_t eeSrc, std::uint32_t iopDst, std::uint32_t size)
{
    if (iopDst == kRpcArgsAddr) {
        argsAddr_ = eeSrc; // RPC arguments: keep them where they are, the call names this address
        return;
    }
    if (iopDst == kIopCmdBuffer) {
        command(eeSrc, size);
        return;
    }
    if (iopDst == 0) {
        // IOP reset request sent before the IOP command buffer address is known (SUBADDR 0).
        const std::uint32_t cid = memory_.load32(eeSrc + 8);
        if (cid == kCmdReset) {
            reset(eeSrc);
            return;
        }
        block("SIF1 transfer to IOP address 0 that is not a reset request (command " + hex(cid) + ")");
        return;
    }
    // Plain data for the IOP: keep a copy in the HLE IOP RAM (OTHERDATA may read it back).
    const std::uint32_t dst = iopDst & (kIopRamSize - 1);
    if (size > kIopRamSize - dst) {
        block("SIF1 transfer of " + std::to_string(size) + " bytes to IOP " + hex(iopDst) + " overruns IOP RAM");
        return;
    }
    memory_.readBytes(eeSrc, std::span<std::uint8_t>(iopRam_.data() + dst, size));
    if (dataListener_) {
        if (auto err = dataListener_(dst, size)) block(*err);
    }
}

void Sif::reset(std::uint32_t a)
{
    // SIF_CMD_RESET (ps2sdk SifCmdResetData): header, int size, int mode, char arg[80].
    const std::uint32_t len = std::min<std::uint32_t>(memory_.load32(a + 0x10), 79);
    std::string path;
    for (std::uint32_t i = 0; i < len; ++i) path.push_back(static_cast<char>(memory_.load8(a + 0x18 + i)));
    log("IOP reset requested: \"" + path + "\" (mode " + std::to_string(memory_.load32(a + 0x14)) + ")");
    if (config_.onIopReset) config_.onIopReset(path);
    // The EE clears CMDINIT/BOOTEND after sending the request and then polls for them; the HLE
    // IOP sets them again once its (modelled) reboot time has passed.
    rebootCountdown_ = kIopRebootPumps;
}

void Sif::command(std::uint32_t a, std::uint32_t size)
{
    const std::uint32_t cid = memory_.load32(a + 8);
    switch (cid) {
    case kCmdReset: reset(a); return;
    case kCmdDmaNotify:
        // Decision (docs/iop-hle.md): no effect. The native IOP side reacts to the data itself
        // (setDataListener) when the transfer lands, so there is nothing left to notify.
        if (size != 16) {
            block("SIF command 0x80000004 with a payload (" + std::to_string(size) + " bytes), not understood");
            return;
        }
        ++dmaNotifies_;
        return;
    case kCmdInit: {
        const std::uint32_t optional = memory_.load32(a + 12);
        if (optional == 0) {
            eeRecvAddr_ = memory_.load32(a + 16) & kEeRamMask;
            log("SIF INIT: EE receive buffer " + hex(eeRecvAddr_));
        } else if (optional == 1) {
            // sceSifInitRpc: the IOP answers by setting software register 0 (RPC ready).
            std::vector<std::uint8_t> p(0x18, 0);
            put32(p, 0, 0x18);
            put32(p, 8, kCmdSetSreg);
            put32(p, 16, 0);
            put32(p, 20, 1);
            sendPacket(std::move(p));
            log("SIF INIT (RPC): answered SETSREG 0 = 1");
        } else {
            block("SIF INIT with optional=" + std::to_string(optional));
        }
        return;
    }
    case kCmdRpcBind: {
        const std::uint32_t sid = memory_.load32(a + 0x20);
        ++stats_[sid].binds;
        if (servers_.count(sid) == 0) {
            block("bind to RPC server " + hex(sid) + ", which has no HLE implementation");
            return;
        }
        log("bind " + hex(sid) + " (" + servers_[sid]->name() + ")");
        sendRpcEnd(a, kCmdRpcBind, sid ^ kServerIdXor, kRpcArgsAddr, 0xDEADCAFEu);
        return;
    }
    case kCmdRpcCall: {
        RpcCall c;
        c.serverId = memory_.load32(a + 0x34) ^ kServerIdXor;
        c.function = memory_.load32(a + 0x20);
        c.sendAddr = argsAddr_;
        c.sendSize = memory_.load32(a + 0x24);
        c.recvAddr = memory_.load32(a + 0x28) & kEeRamMask;
        c.recvSize = memory_.load32(a + 0x2C);
        c.recvMode = memory_.load32(a + 0x30);
        ++stats_[c.serverId].calls[c.function];
        const auto it = servers_.find(c.serverId);
        if (it == servers_.end()) {
            block("call to unbound RPC server " + hex(c.serverId));
            return;
        }
        const auto r = it->second->call(memory_, c);
        if (r.status != RpcStatus::Done) {
            block(std::string(it->second->name()) + " function " + hex(c.function) + ": " + r.detail);
            return;
        }
        sendRpcEnd(a, kCmdRpcCall, 0, 0, 0);
        return;
    }
    case kCmdRpcOtherData: {
        const std::uint32_t src = memory_.load32(a + 0x20) & (kIopRamSize - 1);
        const std::uint32_t dst = memory_.load32(a + 0x24) & kEeRamMask;
        const std::uint32_t n = memory_.load32(a + 0x28);
        if (n > kIopRamSize - src) {
            block("OTHERDATA read past IOP RAM");
            return;
        }
        memory_.writeBytes(dst, std::span<const std::uint8_t>(iopRam_.data() + src, n));
        // The reply names the receive-data structure (word at 0x1C) as its client data.
        std::vector<std::uint8_t> p(0x30, 0);
        put32(p, 0, 0x30);
        put32(p, 4, memory_.load32(a + 4));
        put32(p, 8, kCmdRpcEnd);
        put32(p, 16, memory_.load32(a + 0x10));
        put32(p, 20, memory_.load32(a + 0x14));
        put32(p, 24, memory_.load32(a + 0x18));
        put32(p, 28, memory_.load32(a + 0x1C));
        put32(p, 32, kCmdRpcOtherData);
        sendPacket(std::move(p));
        return;
    }
    default:
        block("SIF command " + hex(cid) + " (" + std::to_string(size) + " bytes) has no HLE implementation");
        return;
    }
}

void Sif::sendRpcEnd(std::uint32_t a, std::uint32_t commandId, std::uint32_t serverData, std::uint32_t buffer,
                     std::uint32_t cbuffer)
{
    // RPC END (ps2sdk SifRpcRendPkt_t): header, rec_id, pkt_addr, rpc_id, client, cid, server, buff, cbuff.
    std::vector<std::uint8_t> p(0x30, 0);
    put32(p, 0, 0x30);
    put32(p, 4, memory_.load32(a + 4));
    put32(p, 8, kCmdRpcEnd);
    put32(p, 16, memory_.load32(a + 0x10)); // rec_id
    put32(p, 20, memory_.load32(a + 0x14)); // pkt_addr
    put32(p, 24, memory_.load32(a + 0x18)); // rpc_id
    put32(p, 28, memory_.load32(a + 0x1C)); // client data
    put32(p, 32, commandId);
    put32(p, 36, serverData);
    put32(p, 40, buffer);
    put32(p, 44, cbuffer);
    sendPacket(std::move(p));
}

void Sif::sendPacket(std::vector<std::uint8_t> packet)
{
    queue_.push_back(std::move(packet));
    pump();
}

void Sif::pump()
{
    if (rebootCountdown_ > 0 && --rebootCountdown_ == 0) {
        smflg |= kSmflgCmdInit | kSmflgBootEnd;
        log("IOP reboot complete (SMFLG CMDINIT | BOOTEND)");
    }
    if (!eeReady_ || queue_.empty() || eeRecvAddr_ == 0) return;
    const auto& p = queue_.front();
    memory_.writeBytes(eeRecvAddr_, p);
    queue_.pop_front();
    eeReady_ = false;
    dmac_.complete(dma::ChSif0);
}

} // namespace p3fes::iop
