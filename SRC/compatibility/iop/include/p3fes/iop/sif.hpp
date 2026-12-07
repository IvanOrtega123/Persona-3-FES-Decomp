// High-level SIF (EE <-> IOP interface) with no IOP CPU (docs/iop-hle.md).
//
// The game's own EE-side SIF libraries (sifcmd / sifrpc, guest code) run unchanged. They talk to
// the IOP through kernel calls (sceSifSetDma, sceSifSetDChain, sceSifGetReg/SetReg), the SIF
// registers at 0x1000F200 and DMA channel 5 (SIF0, IOP -> EE). This class stands in for the IOP
// side of that conversation:
//
//   * SIF1 transfers addressed to the IOP command buffer are decoded as SIF commands
//     (ps2sdk sifcmd.h layout): INIT, BIND, CALL, OTHERDATA and the IOP RESET request.
//   * RPC servers are host objects registered by server id (RpcServer). A BIND to a registered id
//     is answered; a CALL runs the server and answers with an RPC END packet.
//   * Replies go back as SIF0 packets: written to the EE receive buffer the EE announced with
//     INIT, then DMA channel 5 completes, which raises the EE's DMAC interrupt. As on hardware,
//     the next packet waits until the EE handler re-arms the channel (isceSifSetDChain).
//
// Protocol details follow ps2sdk and the Play! emulator's HLE SIF (behaviour reference only).
// Anything this layer does not understand (an unknown command, a bind to a server that does not
// exist, a call a server does not implement) is recorded as `blocked()` with a reason, so the
// executor can stop instead of letting the game spin forever.
#pragma once

#include "p3fes/dma/dmac.hpp"
#include "p3fes/kernel/kernel.hpp"
#include "p3fes/runtime/guest_memory.hpp"

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace p3fes::iop {

inline constexpr std::uint32_t kIopRamSize = 2u * 1024u * 1024u;

// Command ids (ps2sdk sifcmd.h).
inline constexpr std::uint32_t kCmdSetEeRecvAddr = 0x80000000u;
inline constexpr std::uint32_t kCmdSetSreg = 0x80000001u;
inline constexpr std::uint32_t kCmdInit = 0x80000002u;
inline constexpr std::uint32_t kCmdReset = 0x80000003u;
// Header-only system command the game's EE SIF DMA wrapper (SLES-55354 0x005082C8 -> 0x00508200)
// appends to every DMA once SIF commands are initialised (docs/iop-hle.md). Its IOP-side effect is
// unknown.
inline constexpr std::uint32_t kCmdDmaNotify = 0x80000004u;
inline constexpr std::uint32_t kCmdRpcEnd = 0x80000008u;
inline constexpr std::uint32_t kCmdRpcBind = 0x80000009u;
inline constexpr std::uint32_t kCmdRpcCall = 0x8000000Au;
inline constexpr std::uint32_t kCmdRpcOtherData = 0x8000000Cu;

// Fake IOP-side addresses this HLE hands to the EE. They only have to be distinct and non-zero.
inline constexpr std::uint32_t kIopCmdBuffer = 0x0001F000u;   // SUBADDR: where SIF commands go
inline constexpr std::uint32_t kRpcArgsAddr = 0xDEADBEF0u;    // bind reply "buffer": call arguments
inline constexpr std::uint32_t kServerIdXor = 0xACACACACu;    // bind reply "server" = sid ^ this

// SMFLG bits set by the IOP side (ps2sdk sifcmd.h): CMDINIT = SIFCMD ready, BOOTEND = boot done.
inline constexpr std::uint32_t kSmflgCmdInit = 0x20000u;
inline constexpr std::uint32_t kSmflgBootEnd = 0x40000u;
// How many pump() calls (one per executed EE instruction in p3fes-run) an IOP reboot takes before
// the IOP side reports CMDINIT | BOOTEND again. Arbitrary placeholder: the real duration depends
// on the modules in the IOPRP image and is not modelled.
inline constexpr std::uint32_t kIopRebootPumps = 100000u;

// One RPC call as seen by a server. Addresses are EE addresses (the data stays in EE memory).
struct RpcCall {
    std::uint32_t serverId = 0;
    std::uint32_t function = 0;
    std::uint32_t sendAddr = 0;
    std::uint32_t sendSize = 0;
    std::uint32_t recvAddr = 0;   // 0: no reply data expected
    std::uint32_t recvSize = 0;
    std::uint32_t recvMode = 0;
};

enum class RpcStatus : std::uint8_t {
    Done,           // reply data (if any) written to recvAddr; send the RPC END
    Unimplemented,  // the server does not implement this function: block with `detail`
};

struct RpcResult {
    RpcStatus status = RpcStatus::Done;
    std::string detail;
};

class RpcServer {
public:
    virtual ~RpcServer() = default;
    [[nodiscard]] virtual const char* name() const noexcept = 0;
    virtual RpcResult call(runtime::GuestMemory& ee, const RpcCall& call) = 0;
};

struct SifConfig {
    std::function<void(const std::string&)> log;
    // Called when the EE asks for an IOP reboot (the module image path, e.g. "rom0:UDNL cdrom0:...").
    std::function<void(const std::string&)> onIopReset;
};

class Sif final : public kernel::SifBackend {
public:
    Sif(runtime::GuestMemory& memory, dma::Dmac& dmac, SifConfig config = {});

    // Maps the SIF registers (MSCOM/SMCOM/MSFLG/SMFLG/CTRL/BD6) at physical 0x1000F200.
    void install();
    void registerServer(std::uint32_t serverId, std::shared_ptr<RpcServer> server);

    // Delivers the next queued IOP -> EE packet if the EE is ready for it. Call regularly.
    void pump();
    // True while the HLE IOP reboot counts down: pump() counts it once per call, so a run loop that
    // pumps less often than once per instruction keeps pumping per instruction while this is set.
    [[nodiscard]] bool rebooting() const noexcept { return rebootCountdown_ > 0; }
    [[nodiscard]] bool hasPendingPackets() const noexcept { return !queue_.empty(); }
    [[nodiscard]] const std::optional<std::string>& blocked() const noexcept { return blocked_; }
    // The HLE IOP's RAM: data the EE sends to plain IOP addresses lands here (servers may use it).
    [[nodiscard]] std::vector<std::uint8_t>& iopRam() noexcept { return iopRam_; }
    // Called after plain data from the EE has landed in the HLE IOP RAM (iopDst masked to IOP RAM),
    // so an HLE IOP service can react to it as its IOP code would. Returns an error text to block
    // the IOP side, or nothing. One listener; a new one replaces it.
    using DataListener = std::function<std::optional<std::string>(std::uint32_t iopDst, std::uint32_t size)>;
    void setDataListener(DataListener listener) { dataListener_ = std::move(listener); }
    // Count of kCmdDmaNotify commands received (accepted without effect).
    [[nodiscard]] std::uint64_t dmaNotifies() const noexcept { return dmaNotifies_; }

    // Statistics for reports.
    struct ServerStats {
        std::uint64_t binds = 0;
        std::map<std::uint32_t, std::uint64_t> calls; // function -> count
    };
    [[nodiscard]] const std::map<std::uint32_t, ServerStats>& stats() const noexcept { return stats_; }

    // kernel::SifBackend
    std::uint32_t setDma(std::uint32_t transfers, std::uint32_t count) override;
    std::int32_t dmaStat(std::uint32_t id) override;
    void setDChain(bool inInterrupt) override;
    std::uint32_t getReg(std::uint32_t reg) override;
    void setReg(std::uint32_t reg, std::uint32_t value) override;
    void stopDma() override;

    // Register access used by the MMIO device.
    std::uint32_t mscom = 0, smcom = kIopCmdBuffer, msflg = 0, smflg = 0x60000u, ctrl = 0, bd6 = 0;

private:
    void log(const std::string& line) const;
    void block(const std::string& why);
    void receive(std::uint32_t eeSrc, std::uint32_t iopDst, std::uint32_t size);
    void command(std::uint32_t eeAddr, std::uint32_t size);
    void reset(std::uint32_t eeAddr);
    void sendPacket(std::vector<std::uint8_t> packet);
    void sendRpcEnd(std::uint32_t eeAddr, std::uint32_t commandId, std::uint32_t serverData, std::uint32_t buffer,
                    std::uint32_t cbuffer);

    runtime::GuestMemory& memory_;
    dma::Dmac& dmac_;
    DataListener dataListener_;
    std::uint64_t dmaNotifies_ = 0;
    SifConfig config_;
    std::vector<std::uint8_t> iopRam_;
    std::map<std::uint32_t, std::shared_ptr<RpcServer>> servers_;
    std::map<std::uint32_t, ServerStats> stats_;
    std::deque<std::vector<std::uint8_t>> queue_;
    bool eeReady_ = true;          // the EE re-armed SIF0 after the previous packet
    std::uint32_t eeRecvAddr_ = 0; // EE buffer for packets (from INIT), 0 until known
    std::uint32_t argsAddr_ = 0;   // EE address of the last RPC argument block
    std::uint32_t nextDmaId_ = 1;
    std::uint32_t rebootCountdown_ = 0; // > 0 while the HLE IOP is "rebooting"
    // Kernel-held SIF system registers 0x80000000.. (SUBADDR, MAINADDR, RPCINIT). The reset
    // value of RPCINIT follows the Play! HLE (1); the others start at 0.
    std::uint32_t sysreg_[3] = {0, 0, 1};
    std::optional<std::string> blocked_;
};

} // namespace p3fes::iop
