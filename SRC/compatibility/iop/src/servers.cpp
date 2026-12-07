#include "p3fes/iop/servers.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>

namespace p3fes::iop {
namespace {

constexpr std::int32_t kKeNoFile = -203; // IOP kernel error KE_NOFILE
constexpr std::int32_t kKeError = -1;

std::string hex(std::uint32_t v)
{
    char b[16];
    std::snprintf(b, sizeof b, "0x%08X", v);
    return b;
}

// Reads a NUL-terminated string from EE memory, at most `max` bytes.
std::string readString(runtime::GuestMemory& ee, std::uint32_t addr, std::uint32_t max)
{
    std::string s;
    for (std::uint32_t i = 0; i < max; ++i) {
        const auto c = static_cast<char>(ee.load8(addr + i));
        if (c == '\0') break;
        s.push_back(c);
    }
    return s;
}

// Writes reply words to the EE receive buffer, never more than the caller asked for.
void reply(runtime::GuestMemory& ee, const RpcCall& c, std::initializer_list<std::uint32_t> words)
{
    std::uint32_t off = 0;
    for (const auto w : words) {
        if (c.recvAddr == 0 || off + 4 > c.recvSize) return;
        ee.store32(c.recvAddr + off, w);
        off += 4;
    }
}

bool inIopRam(std::uint32_t addr, std::size_t size, std::size_t ramSize)
{
    return addr < ramSize && size <= ramSize - addr;
}

} // namespace

// --- IopHeap -------------------------------------------------------------------------------

IopHeap::IopHeap(std::uint32_t begin, std::uint32_t end) : begin_((begin + 15u) & ~15u), end_(end & ~15u) {}

std::uint32_t IopHeap::allocate(std::uint32_t size)
{
    if (size == 0 || size > end_ - begin_) return 0;
    const std::uint32_t want = (size + 15u) & ~15u;
    std::uint32_t cursor = begin_;
    for (const auto& [addr, len] : blocks_) {
        if (addr - cursor >= want) break;
        cursor = addr + len;
    }
    if (cursor > end_ || end_ - cursor < want) return 0;
    blocks_[cursor] = want;
    return cursor;
}

bool IopHeap::release(std::uint32_t addr)
{
    return blocks_.erase(addr) != 0;
}

std::uint32_t IopHeap::used() const noexcept
{
    std::uint32_t n = 0;
    for (const auto& [a, len] : blocks_) n += len;
    return n;
}

// --- iopheap server ------------------------------------------------------------------------

IopHeapServer::IopHeapServer(IopHeap& heap, std::vector<std::uint8_t>& iopRam, const VirtualDisc& disc)
    : heap_(heap), iopRam_(iopRam), disc_(disc)
{
}

RpcResult IopHeapServer::call(runtime::GuestMemory& ee, const RpcCall& c)
{
    switch (c.function) {
    case 1: { // SifAllocIopHeap(size) -> address (0 on failure)
        reply(ee, c, {heap_.allocate(ee.load32(c.sendAddr))});
        return {};
    }
    case 2: { // SifFreeIopHeap(addr) -> 0 / negative
        reply(ee, c, {heap_.release(ee.load32(c.sendAddr)) ? 0u : static_cast<std::uint32_t>(kKeError)});
        return {};
    }
    case 4: { // sceSifAllocSysMemory(mode, size, addr): { size, mode, addr } -> address (0 on failure)
        // Not in ps2sdk; layout read from the game's call (SLES-55354 0x0050D8D0). IOP sysmem modes:
        // 0 lowest free address (first fit, what IopHeap::allocate does), 1 highest, 2 at addr.
        const std::uint32_t size = ee.load32(c.sendAddr), mode = ee.load32(c.sendAddr + 4);
        if (mode != 0)
            return {RpcStatus::Unimplemented, "AllocSysMemory mode " + std::to_string(mode) + " (only mode 0, lowest address)"};
        reply(ee, c, {heap_.allocate(size)});
        return {};
    }
    case 3: { // SifLoadIopHeap(path, addr): { addr/result; char path[] } (ps2sdk iopheap.c)
        const std::uint32_t addr = ee.load32(c.sendAddr);
        const std::string path = readString(ee, c.sendAddr + 4, c.sendSize > 4 ? c.sendSize - 4 : 0);
        const auto data = disc_.read(path);
        std::int32_t result = 0;
        if (!data) {
            result = kKeNoFile;
        } else if (!inIopRam(addr, data->size(), iopRam_.size())) {
            return {RpcStatus::Unimplemented, "load-heap of \"" + path + "\" (" + std::to_string(data->size()) +
                                                  " bytes) to " + hex(addr) + " does not fit IOP RAM"};
        } else {
            std::copy(data->begin(), data->end(), iopRam_.begin() + addr);
        }
        reply(ee, c, {static_cast<std::uint32_t>(result)});
        return {};
    }
    default:
        return {RpcStatus::Unimplemented, "unknown iopheap function"};
    }
}

// --- LOADFILE server -----------------------------------------------------------------------

LoadFileServer::LoadFileServer(std::vector<std::uint8_t>& iopRam, const VirtualDisc& disc,
                               std::function<void(const std::string&)> log)
    : iopRam_(iopRam), disc_(disc), log_(std::move(log))
{
}

RpcResult LoadFileServer::call(runtime::GuestMemory& ee, const RpcCall& c)
{
    // _lf_module_load_arg / _lf_module_buffer_load_arg: { p; q; char path[252]; char args[252] }.
    constexpr std::uint32_t kPathMax = 252, kArgMax = 252;
    auto readArgs = [&](std::uint32_t len) {
        std::string a;
        for (std::uint32_t i = 0; i < std::min(len, kArgMax); ++i)
            a.push_back(static_cast<char>(ee.load8(c.sendAddr + 8 + kPathMax + i)));
        return a;
    };
    auto record = [&](LoadedModule m) {
        m.id = m.found ? nextId_++ : kKeNoFile;
        if (log_)
            log_("loadfile: " + m.source + (m.found ? " -> module id " + std::to_string(m.id) + " (not executed)"
                                                    : " -> not found"));
        modules_.push_back(m);
        return m;
    };

    switch (c.function) {
    case 0: { // LF_F_MOD_LOAD
        LoadedModule m;
        m.source = readString(ee, c.sendAddr + 8, kPathMax);
        m.args = readArgs(ee.load32(c.sendAddr));
        // rom0: modules are part of the BIOS and always exist; disc modules must be on the disc.
        m.found = m.source.rfind("rom0:", 0) == 0 || disc_.resolve(m.source).has_value();
        m = record(m);
        // modres 0 = RESIDENT_END: what the module's start routine would return. HLE decision,
        // documented in docs/iop-hle.md; the module itself does not run.
        reply(ee, c, {static_cast<std::uint32_t>(m.id), 0u});
        return {};
    }
    case 6: { // LF_F_MOD_BUF_LOAD: the IRX was previously copied into IOP memory
        LoadedModule m;
        m.source = "iop:" + hex(ee.load32(c.sendAddr));
        m.args = readArgs(ee.load32(c.sendAddr + 4));
        m.found = true;
        m = record(m);
        reply(ee, c, {static_cast<std::uint32_t>(m.id), 0u});
        return {};
    }
    case 2: { // LF_F_SET_ADDR: { iop_addr; type; val }
        const std::uint32_t addr = ee.load32(c.sendAddr);
        const std::uint32_t type = ee.load32(c.sendAddr + 4);
        const std::uint32_t val = ee.load32(c.sendAddr + 8);
        const std::uint32_t n = type == 0 ? 1 : type == 1 ? 2 : type == 2 ? 4 : 0;
        if (n == 0 || !inIopRam(addr, n, iopRam_.size()))
            return {RpcStatus::Unimplemented, "SET_ADDR type " + std::to_string(type) + " at " + hex(addr)};
        for (std::uint32_t i = 0; i < n; ++i) iopRam_[addr + i] = static_cast<std::uint8_t>(val >> (8 * i));
        reply(ee, c, {0u});
        return {};
    }
    case 3: { // LF_F_GET_ADDR
        const std::uint32_t addr = ee.load32(c.sendAddr);
        const std::uint32_t type = ee.load32(c.sendAddr + 4);
        const std::uint32_t n = type == 0 ? 1 : type == 1 ? 2 : type == 2 ? 4 : 0;
        if (n == 0 || !inIopRam(addr, n, iopRam_.size()))
            return {RpcStatus::Unimplemented, "GET_ADDR type " + std::to_string(type) + " at " + hex(addr)};
        std::uint32_t v = 0;
        for (std::uint32_t i = 0; i < n; ++i) v |= static_cast<std::uint32_t>(iopRam_[addr + i]) << (8 * i);
        reply(ee, c, {v});
        return {};
    }
    case 0xFF: // LF_F_GET_VERSION, called by the Sony EE library right after binding
        // Four ASCII bytes. The value the game's own IOPRP310 LOADFILE returns is unknown; "...."
        // is what the Play! emulator's HLE returns by default (it uses "2000"/"2020" only for
        // specific titles). Open item in docs/iop-hle.md.
        reply(ee, c, {0x2E2E2E2Eu});
        return {};
    default:
        return {RpcStatus::Unimplemented, "LOADFILE function not implemented in the HLE"};
    }
}

// --- CDVD status servers --------------------------------------------------------------------

const char* CdvdStatusServer::name() const noexcept
{
    return id_ == kServerCdInit ? "cdvd-init" : (id_ == kServerCdDiskReady || id_ == kServerCdDiskReady2) ? "cdvd-diskready" : "cdvd-?";
}

RpcResult CdvdStatusServer::call(runtime::GuestMemory& ee, const RpcCall& c)
{
    if (c.function != 0) return {RpcStatus::Unimplemented, "unknown function"};
    if (id_ == kServerCdInit) {
        reply(ee, c, {1u, 0u, 0u, 0u});
        return {};
    }
    if (id_ == kServerCdDiskReady || id_ == kServerCdDiskReady2) {
        reply(ee, c, {2u}); // SCECdComplete
        return {};
    }
    return {RpcStatus::Unimplemented, "server id not handled by CdvdStatusServer"};
}

// --- CDVD S-commands ------------------------------------------------------------------------

CdvdSCmdServer::CdvdSCmdServer(std::function<std::int64_t()> now) : now_(std::move(now))
{
    if (!now_)
        now_ = [] {
            return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
                .count();
        };
}

RpcResult CdvdSCmdServer::call(runtime::GuestMemory& ee, const RpcCall& c)
{
    switch (c.function) {
    case 1: { // ReadClock: { int result; u8 stat, second, minute, hour, pad, day, month, year } (BCD)
        using namespace std::chrono;
        const sys_seconds t{seconds{now_() + 9 * 3600}};
        const auto day = floor<days>(t);
        const year_month_day ymd{day};
        const hh_mm_ss hms{t - day};
        auto bcd = [](unsigned v) { return static_cast<std::uint32_t>(((v / 10) << 4) | (v % 10)); };
        const std::uint32_t w0 = 0u | (bcd(static_cast<unsigned>(hms.seconds().count())) << 8) |
                                 (bcd(static_cast<unsigned>(hms.minutes().count())) << 16) |
                                 (bcd(static_cast<unsigned>(hms.hours().count())) << 24);
        const std::uint32_t w1 = 0u | (bcd(static_cast<unsigned>(ymd.day())) << 8) |
                                 (bcd(static_cast<unsigned>(ymd.month())) << 16) |
                                 (bcd(static_cast<unsigned>(static_cast<int>(ymd.year()) % 100)) << 24);
        reply(ee, c, {1u, w0, w1, 0u});
        return {};
    }
    case 3: reply(ee, c, {0x14u}); return {};
    case 4: reply(ee, c, {0u}); return {};
    case 5: reply(ee, c, {1u, 0u}); return {};
    case 12: reply(ee, c, {0x0Au}); return {};
    case 34: reply(ee, c, {1u}); return {};
    default: return {RpcStatus::Unimplemented, "CDVD S-command not implemented in the HLE"};
    }
}

// --- DBCMAN --------------------------------------------------------------------------------

RpcResult DbcmanServer::call(runtime::GuestMemory& ee, const RpcCall& c)
{
    if (id_ != kServerDbcman) return {RpcStatus::Unimplemented, "no call to this DBCMAN server is understood yet"};
    switch (c.function) {
    case 0x80001304u: // SetWorkAddr
        workAddr_ = ee.load32(c.sendAddr + 4) & 0x01FFFFFFu;
        if (workAddr_ != 0) ee.writeBytes(workAddr_, common_);
        reply(ee, c, {1u});
        return {};
    case 0x80001363u: reply(ee, c, {0x320u}); return {};
    case 0x80001301u: case 0x80001302u: case 0x80001303u: case 0x80001315u: case 0x80001316u:
    case 0x80001317u: case 0x80001318u: case 0x80001319u: case 0x8000131Au: case 0x8000131Du:
        return {RpcStatus::Unimplemented, "DBCMAN function not reverse-engineered yet"};
    default: {
        // No table entry: DBCMAN returns the buffer as it received it.
        const std::uint32_t n = std::min(c.sendSize, c.recvSize);
        if (c.recvAddr != 0 && n != 0 && c.recvAddr != c.sendAddr) {
            std::vector<std::uint8_t> tmp(n);
            ee.readBytes(c.sendAddr, tmp);
            ee.writeBytes(c.recvAddr, tmp);
        }
        return {};
    }
    }
}

} // namespace p3fes::iop
