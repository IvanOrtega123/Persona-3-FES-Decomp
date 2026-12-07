// IOP side of CRI's DTX transfer layer, as CRI_ADXI.IRX implements it (docs/cri-adx-replacement.md).
//
// The game's EE code (DTX 1.10) binds RPC server 0x90000200, creates transfer channels on the IOP
// with function 2, destroys them with 3, and calls functions 0x400 + n that CRI's IOP modules
// register (PS2RNA 8-0x11, SJX 0x20-0x2A, others 1-3). A channel is a ping-pong exchange: the EE
// DMAs its buffer to the IOP buffer with a sequence number in the last 0x40 bytes; the IOP takes
// the data, fills its buffer and DMAs it back with the next sequence number.
//
// This class stands in for that IOP code; what each channel and function means is supplied by
// the native replacements of CRI's IOP modules through attach() and setUserFunction().
#pragma once

#include "p3fes/iop/sif.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace p3fes::cri {

inline constexpr std::uint32_t kServerDtx = 0x90000200u;

struct DtxChannelHandler {
    // The EE's data (channel size - 0x40 bytes). Returns an error text to stop.
    std::function<std::optional<std::string>(std::span<const std::uint8_t> data)> receive;
    // Fills the reply sent back to the EE (channel size - 0x40 bytes).
    std::function<std::optional<std::string>(std::span<std::uint8_t> reply)> send;
};

class DtxServer final : public iop::RpcServer {
public:
    // A user function gets the call's data (resized to cover the reply) and edits it in place,
    // as the IOP functions do with their RPC buffer; the first recvSize bytes go back to the EE.
    using UserFunction = std::function<iop::RpcResult(std::vector<std::uint8_t>& buffer)>;

    static constexpr unsigned kChannels = 16;
    static constexpr std::uint32_t kTrailer = 0x40;       // sequence block at the end of each buffer
    static constexpr std::uint32_t kSequenceOffset = 0x3C; // within the trailer
    // Decision: the IOP returns a pointer to its channel object, which the EE only passes back.
    static constexpr std::uint32_t kHandleBase = 0x00DE0000u;
    static constexpr std::uint32_t kHandleStride = 0x44;

    DtxServer(iop::Sif& sif, runtime::GuestMemory& ee, std::function<void(const std::string&)> log = {});

    [[nodiscard]] const char* name() const noexcept override { return "cri-dtx"; }
    iop::RpcResult call(runtime::GuestMemory& ee, const iop::RpcCall& call) override;

    void setUserFunction(unsigned n, UserFunction fn);
    void attach(unsigned channel, DtxChannelHandler handler);

    // For Sif::setDataListener: runs the IOP side of a channel whose buffer just received data.
    std::optional<std::string> onIopData(std::uint32_t iopDst, std::uint32_t size);

    struct Channel {
        bool active = false;
        std::uint32_t eeBuf = 0, iopBuf = 0, size = 0;
        std::uint32_t sequence = 0;
        bool waiting = true; // waiting for the EE's data (the IOP side starts this way)
        std::uint64_t exchanges = 0;
    };
    [[nodiscard]] const Channel& channel(unsigned id) const { return channels_.at(id); }

private:
    std::uint32_t create(std::uint32_t id, std::uint32_t eeBuf, std::uint32_t iopBuf, std::uint32_t size);
    void log(const std::string& line) const;

    iop::Sif& sif_;
    runtime::GuestMemory& ee_;
    std::function<void(const std::string&)> log_;
    std::array<Channel, kChannels> channels_{};
    std::array<DtxChannelHandler, kChannels> handlers_{};
    std::array<UserFunction, 0x40> user_{};
};

} // namespace p3fes::cri
