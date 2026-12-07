#include "p3fes/iop/cdvd_disc.hpp"

#include <cstring>

namespace p3fes::iop {

CdSearchFileServer::CdSearchFileServer(const DiscSectors* disc, std::function<void(const std::string&)> log)
    : disc_(disc), log_(std::move(log))
{
}

RpcResult CdSearchFileServer::call(runtime::GuestMemory& ee, const RpcCall& c)
{
    if (c.function != 0) return {RpcStatus::Unimplemented, "sceCdSearchFile: function " + std::to_string(c.function)};
    if (!disc_) return {RpcStatus::Unimplemented, "sceCdSearchFile: no sector map for the disc (re-run p3fes-extract)"};
    if (c.sendSize < 0x12C) return {RpcStatus::Unimplemented, "sceCdSearchFile: request smaller than 0x12C bytes"};
    std::string name;
    for (std::uint32_t i = 0; i < 256; ++i) {
        const auto ch = ee.load8(c.sendAddr + 0x24 + i);
        if (ch == 0) break;
        name.push_back(static_cast<char>(ch));
    }
    const std::uint32_t dest = ee.load32(c.sendAddr + 0x124);
    const std::uint32_t layer = ee.load32(c.sendAddr + 0x128);
    // The image is single-layer (p3fes-extract reads one ISO 9660 volume).
    if (layer != 0) return {RpcStatus::Unimplemented, "sceCdLayerSearchFile on layer " + std::to_string(layer)};
    const auto* e = disc_->find(name);
    std::uint32_t result = 0;
    if (e) {
        // sceCdlFILE. Decision: the name is the directory record's identifier cut to 16 bytes and
        // the date and flag are zero; what the real CDVD manager puts there is not verified, and the
        // extraction does not keep record dates (docs/iop-hle.md §5).
        std::uint8_t f[0x24] = {};
        std::memcpy(f + 0, &e->lba, 4);
        std::memcpy(f + 4, &e->size, 4);
        std::memcpy(f + 8, e->rawName.data(), std::min<std::size_t>(e->rawName.size(), 16));
        for (std::uint32_t i = 0; i < sizeof f; ++i) ee.store8(dest + i, f[i]);
        result = 1;
    }
    if (log_)
        log_("cdvd: search \"" + name + "\" -> " + (e ? "lsn " + std::to_string(e->lba) + ", " + std::to_string(e->size) + " bytes" : std::string("not found")));
    if (c.recvAddr && c.recvSize >= 4) ee.store32(c.recvAddr, result);
    return {};
}

CdNCmdServer::CdNCmdServer(const DiscSectors* disc, std::function<void(const std::string&)> log)
    : disc_(disc), log_(std::move(log))
{
}

RpcResult CdNCmdServer::call(runtime::GuestMemory& ee, const RpcCall& c)
{
    auto arg = [&](unsigned i) { return c.sendSize >= (i + 1) * 4 ? ee.load32(c.sendAddr + i * 4) : 0u; };
    if (c.function == 0xE) {
        // N-command disk ready (game 0x005122F0: no arguments, 4-byte reply; 6 means busy). Reads
        // complete inside their call here, so the drive is never busy: 2 (SCECdComplete), the value
        // the 0x8000059A/0x8000059C disk-ready servers give.
        if (c.recvAddr && c.recvSize >= 4) ee.store32(c.recvAddr, 2);
        return {};
    }
    if (c.function != 1) {
        std::string args;
        for (unsigned i = 0; i < 6 && i * 4 < c.sendSize; ++i) args += (i ? ", " : "") + std::to_string(arg(i));
        return {RpcStatus::Unimplemented,
                "CDVD N-command " + std::to_string(c.function) + " (" + std::to_string(c.sendSize) + " bytes: " + args + ") not implemented"};
    }
    if (!disc_) return {RpcStatus::Unimplemented, "sceCdRead: no sector map for the disc (re-run p3fes-extract)"};
    if (c.sendSize < 24) return {RpcStatus::Unimplemented, "sceCdRead: request smaller than 24 bytes"};
    const std::uint32_t lbn = arg(0), count = arg(1), buf = arg(2), mode = arg(3), align = arg(4), pos = arg(5);
    const std::uint32_t pattern = (mode >> 16) & 0xFF;
    if (pattern != 0)
        return {RpcStatus::Unimplemented, "sceCdRead with data pattern " + std::to_string(pattern) + " (only 2048-byte sectors)"};
    std::vector<std::uint8_t> data(static_cast<std::size_t>(count) * DiscSectors::kSectorSize);
    if (auto err = disc_->read(lbn, count, data)) return {RpcStatus::Unimplemented, "sceCdRead: " + *err};
    ee.writeBytes(buf, data);
    if (align) {
        ee.store32(align + 0, 0); // size1
        ee.store32(align + 4, 0); // size2
    }
    if (pos) ee.store32(pos, static_cast<std::uint32_t>(data.size()));
    sectorsRead_ += count;
    if (log_)
        log_("cdvd: read " + std::to_string(count) + " sector(s) at " + std::to_string(lbn) + " -> EE " +
             std::to_string(buf));
    return {};
}

} // namespace p3fes::iop
