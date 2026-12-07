#include "p3fes/cri/ps2rna.hpp"

#include <cstdio>
#include <cstring>

namespace p3fes::cri {

namespace {

std::uint32_t word(const std::vector<std::uint8_t>& b, std::size_t at)
{
    std::uint32_t v = 0;
    if (b.size() >= at + 4) std::memcpy(&v, b.data() + at, 4);
    return v;
}

void put(std::vector<std::uint8_t>& b, std::size_t at, std::uint32_t v)
{
    if (b.size() < at + 4) b.resize(at + 4, 0);
    std::memcpy(b.data() + at, &v, 4);
}

iop::RpcResult notReplaced(unsigned n)
{
    char t[64];
    std::snprintf(t, sizeof t, "cri ps2rna: IOP function 0x%X not replaced", n);
    return {iop::RpcStatus::Unimplemented, t};
}

} // namespace

Ps2rnaIop::Ps2rnaIop(DtxServer& dtx, std::function<void(const std::string&)> log) : log_(std::move(log))
{
    for (unsigned n = 8; n <= 0x11; ++n) {
        if (n == 0xB || n == 0xC) continue;
        dtx.setUserFunction(n, [n](std::vector<std::uint8_t>&) { return notReplaced(n); });
    }
    // 0x1494: set the output mode from +0, then shut the engine down (0x20C8) and initialise it
    // again (0x1FAC). The shutdown is not modelled: stop if the engine is already up.
    dtx.setUserFunction(0xB, [this](std::vector<std::uint8_t>& b) {
        if (inits_ != 0)
            return iop::RpcResult{iop::RpcStatus::Unimplemented,
                                  "cri ps2rna: output mode change with the engine running (restart) not replaced"};
        setMode(word(b, 0));
        ++inits_;
        return iop::RpcResult{};
    });
    // 0x14C8: base sampling frequency from +0, initialise the engine (once; 0x1FAC counts calls
    // and only the first does the work), return the output mode in +0.
    dtx.setUserFunction(0xC, [this](std::vector<std::uint8_t>& b) {
        frequency_ = word(b, 0);
        ++inits_;
        if (log_)
            log_("cri ps2rna: engine init, base frequency " + std::to_string(frequency_) + " Hz, output mode " +
                 std::to_string(mode_) + " (PLACEHOLDER: no SPU2 voices set up, no audio)");
        put(b, 0, mode_);
        return iop::RpcResult{};
    });
}

void Ps2rnaIop::setMode(std::uint32_t mode)
{
    // 0x1798: only 0, 1 and 2 are accepted; others leave the mode unchanged.
    if (mode <= 2) mode_ = mode;
}

} // namespace p3fes::cri
