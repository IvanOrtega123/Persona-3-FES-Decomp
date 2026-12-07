#include "p3fes/sk/hardware_synth.hpp"

#include <cctype>
#include <cstdio>
#include <cstdlib>

namespace p3fes::sk {

using hle::HookOutcome;

namespace {

constexpr std::uint32_t kErrorUnknownCommand = 0xFFFFFECAu; // -0x136

std::string describe(const char* what, std::uint32_t kind, const std::array<std::uint32_t, 6>& a)
{
    char b[200];
    std::snprintf(b, sizeof b, "%s (kind %u: 0x%X, 0x%X, 0x%X, 0x%X, 0x%X, 0x%X)", what, kind, a[0], a[1], a[2], a[3],
                  a[4], a[5]);
    return b;
}

} // namespace

HardwareSynth::HardwareSynth(unsigned maxEntry) : banks_(maxEntry) {}

unsigned HardwareSynth::maxEntryFromArgs(std::string_view args, std::string* warning)
{
    unsigned result = kDefaultMaxEntry;
    std::size_t pos = 0;
    while (pos < args.size()) {
        std::size_t end = args.find('\0', pos);
        if (end == std::string_view::npos) end = args.size();
        const std::string arg(args.substr(pos, end - pos));
        pos = end + 1;
        if (arg.size() <= 9 || arg.compare(0, 9, "maxentry=") != 0) continue;
        if (!std::isdigit(static_cast<unsigned char>(arg[9]))) continue;
        const long v = std::strtol(arg.c_str() + 9, nullptr, 10);
        if (v >= 1 && v <= 16) {
            result = static_cast<unsigned>(v);
        } else {
            if (warning) *warning = "SKHSYNTH: invalid maxentry " + std::to_string(v) + ", set to default=8";
            result = kDefaultMaxEntry;
        }
    }
    return result;
}

HookOutcome HardwareSynth::command(std::uint32_t kind, const std::array<std::uint32_t, 6>& a, std::uint32_t& result)
{
    switch (kind) {
    case 0:
        return bank(a, result);
    case 1:
    case 2:
    case 3:
        return HookOutcome::stop(describe("Standard Kit: hardware synthesizer command not replaced (audio deferred)", kind, a));
    default:
        result = kErrorUnknownCommand;
        return HookOutcome::returned();
    }
}

HookOutcome HardwareSynth::bank(const std::array<std::uint32_t, 6>& a, std::uint32_t& result)
{
    const std::uint32_t sub = a[0];
    if (sub == 5)
        return HookOutcome::stop(describe("Standard Kit: bank attach to a MODHSYN port not replaced (audio deferred)", 0, a));
    if (sub < 1 || sub > 3) {
        result = kErrorUnknownCommand;
        return HookOutcome::returned();
    }
    std::uint32_t slot = a[1];
    if (slot == 0xFFFFFFFFu) {
        slot = 0;
        while (slot < banks_.size() && (banks_[slot].flags & 3u) != 0) ++slot;
    }
    if (slot >= banks_.size()) {
        result = kErrorNoSlot;
        return HookOutcome::returned();
    }
    Bank& b = banks_[slot];
    if (sub == 1) { // 0x0888: header {IOP address, size}
        b.headerIop = a[2];
        b.headerSize = a[3];
    } else if (sub == 2) { // 0x0940: body {SPU address, size}
        b.bodySpu = a[2];
        b.bodySize = a[3];
    } else { // 0x09F8: header IOP address, header size, body SPU address, body size
        b.headerIop = a[2];
        b.headerSize = a[3];
        b.bodySpu = a[4];
        b.bodySize = a[5];
    }
    b.flags |= sub;
    result = slot;
    return HookOutcome::returned();
}

} // namespace p3fes::sk
