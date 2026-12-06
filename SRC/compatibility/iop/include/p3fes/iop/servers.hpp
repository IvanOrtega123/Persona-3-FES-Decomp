// HLE replacements for the standard IOP RPC servers the EE SDK libraries talk to
// (docs/iop-hle.md). No IOP code runs: each server answers the RPC protocol of its ps2sdk / Sony
// counterpart directly. Argument layouts follow ps2sdk (iopheap.c, loadfile-common.h), which is
// wire-compatible with the Sony EE libraries the game links.
//
// What each server does NOT do is stated explicitly; an unsupported function is reported as
// RpcStatus::Unimplemented so the run stops with a reason.
#pragma once

#include "p3fes/iop/sif.hpp"
#include "p3fes/iop/virtual_disc.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace p3fes::iop {

inline constexpr std::uint32_t kServerIopHeap = 0x80000003u;
inline constexpr std::uint32_t kServerLoadFile = 0x80000006u;
// CDVD file service (cdvdfsv) servers, ids from ps2sdk libcdvd.
inline constexpr std::uint32_t kServerCdInit = 0x80000592u;
inline constexpr std::uint32_t kServerCdSCmd = 0x80000593u;
inline constexpr std::uint32_t kServerCdNCmd = 0x80000595u;
inline constexpr std::uint32_t kServerCdSearchFile = 0x80000597u;
inline constexpr std::uint32_t kServerCdDiskReady = 0x8000059Au;

// First-fit allocator for IOP memory handed out by the iopheap server. The range is an HLE choice
// (no IOP kernel or modules occupy IOP RAM here); allocations are 16-byte aligned.
class IopHeap {
public:
    IopHeap(std::uint32_t begin, std::uint32_t end);
    [[nodiscard]] std::uint32_t allocate(std::uint32_t size); // 0 when out of memory
    [[nodiscard]] bool release(std::uint32_t addr);           // false: not an allocated block
    [[nodiscard]] std::uint32_t used() const noexcept;

private:
    std::uint32_t begin_, end_;
    std::map<std::uint32_t, std::uint32_t> blocks_; // addr -> size
};

// Server 0x80000003 (iopheap): 1 = alloc(size) -> addr, 2 = free(addr) -> result,
// 3 = load-heap(addr, path): read a disc file into IOP memory.
class IopHeapServer final : public RpcServer {
public:
    IopHeapServer(IopHeap& heap, std::vector<std::uint8_t>& iopRam, const VirtualDisc& disc);
    [[nodiscard]] const char* name() const noexcept override { return "iopheap"; }
    RpcResult call(runtime::GuestMemory& ee, const RpcCall& c) override;

private:
    IopHeap& heap_;
    std::vector<std::uint8_t>& iopRam_;
    const VirtualDisc& disc_;
};

// A module the EE asked the IOP to load. The IRX is not executed (docs/iop-hle.md, "Modules"):
// its services, if the game uses them, must exist as HLE RPC servers.
struct LoadedModule {
    std::int32_t id = 0;
    std::string source;     // device path, or "iop:0x..." for a module loaded from an IOP buffer
    std::string args;       // NUL-separated argument block, as sent
    bool found = false;     // the file exists (disc) or is a BIOS module (rom0:)
};

// Server 0x80000006 (LOADFILE). Implemented: MOD_LOAD (0), SET_ADDR (2), GET_ADDR (3),
// MOD_BUF_LOAD (6), GET_VERSION (0xFF). A disc module that does not exist answers KE_NOFILE (-203) as the real
// LOADFILE does. Everything else is Unimplemented.
class LoadFileServer final : public RpcServer {
public:
    LoadFileServer(std::vector<std::uint8_t>& iopRam, const VirtualDisc& disc,
                   std::function<void(const std::string&)> log = {});
    [[nodiscard]] const char* name() const noexcept override { return "loadfile"; }
    RpcResult call(runtime::GuestMemory& ee, const RpcCall& c) override;
    [[nodiscard]] const std::vector<LoadedModule>& modules() const noexcept { return modules_; }

private:
    std::vector<std::uint8_t>& iopRam_;
    const VirtualDisc& disc_;
    std::function<void(const std::string&)> log_;
    std::vector<LoadedModule> modules_;
    std::int32_t nextId_ = 0x20;
};

// CDVD servers that need no disc access. The drive is modelled as always holding the game disc,
// spun up and ready (the runtime serves extracted files; there is no tray or drive state).
//   0x80000592 init: fn 0 (sceCdInit(mode)) -> { result 1, cdvdfsv version, cdvdman version,
//              verbose }. The version words are 0, which ps2sdk documents as what a pre-2.0 IOP
//              reports; the real values of the game's IOPRP310 modules are an open item.
//   0x8000059A disk ready: fn 0 (sceCdDiskReady(mode)) -> 2 (SCECdComplete).
class CdvdStatusServer final : public RpcServer {
public:
    explicit CdvdStatusServer(std::uint32_t serverId) : id_(serverId) {}
    [[nodiscard]] const char* name() const noexcept override;
    RpcResult call(runtime::GuestMemory& ee, const RpcCall& c) override;

private:
    std::uint32_t id_;
};

// 0x80000593 CDVD S-commands (blocking drive commands). Implemented (ps2sdk scmd.c numbering):
//   1 ReadClock  -> { 1, sceCdCLOCK } from the host clock, in JST (UTC+9) like the console RTC
//   3 GetDiskType -> 0x14 (SCECdPS2DVD: the game ships on a DVD)
//   4 GetError -> 0, 5 TrayReq -> { 1, tray-changed 0 }, 12 Status -> 0x0A (SCECdStatPause:
//     spun up, idle; an assumption), 34 Mmode -> 1.
// Anything else is Unimplemented.
class CdvdSCmdServer final : public RpcServer {
public:
    // `now` supplies the wall clock (seconds since the Unix epoch, UTC); injectable for tests.
    explicit CdvdSCmdServer(std::function<std::int64_t()> now = {});
    [[nodiscard]] const char* name() const noexcept override { return "cdvd-scmd"; }
    RpcResult call(runtime::GuestMemory& ee, const RpcCall& c) override;

private:
    std::function<std::int64_t()> now_;
};

// 0x80001300 DBCMAN (Sony device bus controller manager, used by libmc2/libpad2 through
// SIO2D). Not in ps2sdk: the protocol is read from the game's own EE client (libdbc, strings
// "sceDbc*" near 0x7C0960 in SLES-55354). Implemented so far:
//   0x80001363 GetVersion: { version } in a 0x90-byte buffer. libdbc accepts any value whose
//              bits 4..15 are 0x32 (code at 0x0051E6B4) and prints itself as 3.20, so the HLE
//              answers 0x320.
// Everything else is Unimplemented until its EE-side contract has been read.
inline constexpr std::uint32_t kServerDbcman = 0x80001300u;

class DbcmanServer final : public RpcServer {
public:
    [[nodiscard]] const char* name() const noexcept override { return "dbcman"; }
    RpcResult call(runtime::GuestMemory& ee, const RpcCall& c) override;
};

} // namespace p3fes::iop
