#include "p3fes/sk/hardware_synth.hpp"

#include <cstdio>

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

HookOutcome HardwareSynth::command(std::uint32_t kind, const std::array<std::uint32_t, 6>& a, std::uint32_t& result,
                                   Tracks* tracks)
{
    switch (kind) {
    case 0:
        return bank(a, result, tracks);
    case 2:
        return portCommand(a[0], a[1], a[2], a[3], result, tracks);
    case 1:
    case 3:
        return HookOutcome::stop(describe("Standard Kit: hardware synthesizer command not replaced (audio deferred)", kind, a));
    default:
        result = kErrorUnknownCommand;
        return HookOutcome::returned();
    }
}

HookOutcome HardwareSynth::bank(const std::array<std::uint32_t, 6>& a, std::uint32_t& result, Tracks* tracks)
{
    const std::uint32_t sub = a[0];
    if (sub == 5) return attach(a, result, tracks);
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

HookOutcome HardwareSynth::portCommand(std::uint32_t port, std::uint32_t sub, std::uint32_t x, std::uint32_t y,
                                       std::uint32_t& result, Tracks* tracks)
{
    const std::array<std::uint32_t, 6> a{port, sub, x, y, 0, 0};
    if (!tracks)
        return HookOutcome::stop(describe("Standard Kit: synthesizer port command needs SKSOUND's track table (its "
                                          "module arguments were not provided)",
                                          2, a));
    if (port >= tracks->count()) { // 0x0EB8
        result = kErrorNoSlot;
        return HookOutcome::returned();
    }
    if (sub > 2) {
        if (sub == 0x1E || sub == 0x1F || sub == 0x70 || sub == 0x71)
            return HookOutcome::stop(describe("Standard Kit: hardware synthesizer command not replaced (audio deferred)", 2, a));
        result = kErrorUnknownCommand;
        return HookOutcome::returned();
    }
    if (switches_.size() < tracks->count()) switches_.resize(tracks->count());
    PortSwitches& p = switches_[port];
    if (sub == 0) p.byte2 = x != 0; // 0x0F3C
    if (sub == 1) p.byte3 = x != 0; // 0x0F80
    if (sub == 2) {                 // 0x0FC0
        p.byte2 = x != 0;
        p.byte3 = y != 0;
    }
    result = 0;
    return HookOutcome::returned();
}

HookOutcome HardwareSynth::attach(const std::array<std::uint32_t, 6>& a, std::uint32_t& result, Tracks* tracks)
{
    if (!tracks)
        return HookOutcome::stop(describe("Standard Kit: bank attach needs SKSOUND's track table (its module arguments "
                                          "were not provided)",
                                          0, a));
    std::uint32_t track = a[1];
    if (track == 0xFFFFFFFFu) { // 0x0AE8: first track whose flags & 3 are 0
        track = 0;
        while (track < tracks->count() && (tracks->flags(track) & Tracks::kInUse) != 0) ++track;
    }
    if (track >= tracks->count()) { // 0x0B38
        result = kErrorNoSlot;
        return HookOutcome::returned();
    }
    const std::uint32_t oldFlags = tracks->flags(track); // 0x0B44: SKSOUND export 10
    const std::uint32_t slot = a[2];
    if (slot >= banks_.size()) { // 0x0B64
        result = kErrorNoSlot;
        return HookOutcome::returned();
    }
    if ((banks_[slot].flags & 3u) != 3u) { // 0x0B9C
        result = kErrorBankIncomplete;
        return HookOutcome::returned();
    }
    if (static_cast<std::int32_t>(a[3]) >= 16) { // 0x0BB8: signed compare
        result = kErrorBadValue;
        return HookOutcome::returned();
    }
    // 0x0C08: MODHSYN export 6. PLACEHOLDER: MODHSYN is not modelled; its result is taken as 0.
    if (attachments_.size() < tracks->count()) attachments_.resize(tracks->count());
    attachments_[track] = Attachment{true, slot, a[3]};
    tracks->setFlags(track, oldFlags | 2u); // 0x0C34: SKSOUND export 9
    result = track;
    return HookOutcome::returned();
}

} // namespace p3fes::sk
