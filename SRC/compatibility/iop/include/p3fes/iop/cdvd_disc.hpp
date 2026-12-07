// CDVD servers that need the disc's sector layout (docs/iop-hle.md §5), served from DiscSectors.
#pragma once

#include "p3fes/iop/disc_sectors.hpp"
#include "p3fes/iop/sif.hpp"

#include <functional>
#include <string>

namespace p3fes::iop {

// 0x80000597 sceCdSearchFile / sceCdLayerSearchFile (function 0). Layout read from the game's
// libcdvd (SLES-55354 0x00511F40-0x005120E0): the EE sends 0x12C bytes {+0x00 0x24-byte result
// area, +0x24 name[256], +0x124 EE address for the result, +0x128 layer} and expects 4 bytes back
// (1 found, 0 not). On success the IOP writes sceCdlFILE (0x24 bytes: lsn, size, name[16], date[8],
// flag) to the EE address, which the game copies out.
class CdSearchFileServer final : public RpcServer {
public:
    CdSearchFileServer(const DiscSectors* disc, std::function<void(const std::string&)> log = {});
    [[nodiscard]] const char* name() const noexcept override { return "cdvd-searchfile"; }
    RpcResult call(runtime::GuestMemory& ee, const RpcCall& c) override;

private:
    const DiscSectors* disc_;
    std::function<void(const std::string&)> log_;
};

// 0x80000595 CDVD N-commands. Implemented: 1 sceCdRead (ps2sdk ncmd.c layout, 24 bytes: lbn,
// sector count, EE buffer, mode {trycount, spindle, data pattern}, EE address of the alignment
// record, EE address of the read position word). The sectors are written to the EE buffer in one
// piece and the alignment record says there is nothing left to copy (sizes 0), which leaves the EE
// memory as the original's split transfer does. Decision: the read completes inside the call (no
// drive timing). Only 2048-byte sectors (pattern 0) are served. 0xE (N-command disk ready, layout
// from the game's 0x005122F0) answers 2, never busy. Everything else is Unimplemented. The game's
// read (SLES-55354 0x00512DC0) builds exactly this packet; its end callback 0x00511AE8 copies the
// alignment record's head/tail bytes only when their sizes are above 0.
class CdNCmdServer final : public RpcServer {
public:
    CdNCmdServer(const DiscSectors* disc, std::function<void(const std::string&)> log = {});
    [[nodiscard]] const char* name() const noexcept override { return "cdvd-ncmd"; }
    RpcResult call(runtime::GuestMemory& ee, const RpcCall& c) override;

    [[nodiscard]] std::uint64_t sectorsRead() const noexcept { return sectorsRead_; }

private:
    const DiscSectors* disc_;
    std::function<void(const std::string&)> log_;
    std::uint64_t sectorsRead_ = 0;
};

} // namespace p3fes::iop
