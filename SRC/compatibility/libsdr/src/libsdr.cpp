#include "p3fes/libsdr/libsdr.hpp"

#include <cstdio>

namespace p3fes::libsdr {

using hle::HookOutcome;

namespace {

std::string text(const char* what, std::uint32_t v)
{
    char b[160];
    std::snprintf(b, sizeof b, "%s 0x%04X", what, v);
    return b;
}

} // namespace

Libsdr::Libsdr(LibsdrConfig config) : config_(std::move(config)) {}

void Libsdr::log(const std::string& line) const
{
    if (config_.log) config_.log(line);
}

hle::HookHandler Libsdr::notReplaced(std::string what)
{
    return [what = std::move(what)](ee::EEState&, runtime::GuestMemory&) {
        return HookOutcome::stop("libsdr entry point not replaced: " + what);
    };
}

void Libsdr::setUserCommand(unsigned index, UserCommand handler)
{
    if (index < user_.size()) user_[index] = std::move(handler);
}

HookOutcome Libsdr::remoteInit(ee::EEState& s, runtime::GuestMemory& m)
{
    // The original binds 0x80000701 (retrying until bound), clears the completion function and
    // its $gp, and flushes the data cache. Binding cannot fail here.
    if (config_.endFunctionWord) m.store32(config_.endFunctionWord, 0);
    if (config_.endFunctionGpWord) m.store32(config_.endFunctionGpWord, 0);
    initialized_ = true;
    log("libsdr: remote init");
    hle::setResult(s, 0);
    return HookOutcome::returned();
}

HookOutcome Libsdr::remote(ee::EEState& s, runtime::GuestMemory& m)
{
    const std::uint32_t wait = hle::argument(s, 0);
    const std::uint32_t cmd = hle::argument(s, 1);
    std::array<std::uint32_t, 6> a{};
    for (unsigned i = 0; i < a.size(); ++i) a[i] = hle::argument(s, 2 + i);
    if (!initialized_) return HookOutcome::stop(text("libsdr: remote call before remote init, command", cmd));
    // A no-wait call returns before the IOP answers and later runs the completion function; its
    // immediate return value is not the result. Not needed so far.
    if (wait == 0) return HookOutcome::stop(text("libsdr: no-wait remote call not replaced, command", cmd));
    ++counts_[cmd];
    std::uint32_t result = 0;
    auto out = dispatch(s, m, cmd, a, result);
    if (out.action == HookOutcome::Action::Return) hle::setResult(s, result);
    return out;
}

HookOutcome Libsdr::dispatch(ee::EEState& s, runtime::GuestMemory& m, std::uint32_t cmd,
                             const std::array<std::uint32_t, 6>& a, std::uint32_t& result)
{
    const auto entry = static_cast<std::uint16_t>(a[0]);
    audio::Libsd::Error err;
    switch (cmd) {
    case command::kSetParam: err = libsd_.setParam(entry, static_cast<std::uint16_t>(a[1])); break;
    case command::kGetParam: {
        std::uint16_t v = 0;
        err = libsd_.getParam(entry, v);
        result = v;
        break;
    }
    case command::kSetSwitch:
        err = libsd_.setSwitch(entry, a[1]);
        if (!err && (entry >> 8) == audio::reg::kKon && a[1])
            log(text("libsdr: key on (PLACEHOLDER, not rendered), voices", a[1]));
        break;
    case command::kGetSwitch: err = libsd_.getSwitch(entry, result); break;
    case command::kSetAddr: err = libsd_.setAddr(entry, a[1]); break;
    case command::kGetAddr: err = libsd_.getAddr(entry, result); break;
    case command::kSetCoreAttr: err = libsd_.setCoreAttr(entry, static_cast<std::uint16_t>(a[1])); break;
    case command::kGetCoreAttr: {
        std::uint16_t v = 0;
        err = libsd_.getCoreAttr(entry, v);
        result = v;
        break;
    }
    case command::kSetTransIntrHandler: {
        // a0 = core, a1 = EE handler, a2 = its argument; returns the previous handler (the
        // original keeps the handlers on the EE and tells the IOP only whether one is set).
        const unsigned core = a[0] ? 1 : 0;
        result = transHandler_[core];
        transHandler_[core] = a[1];
        return HookOutcome::returned();
    }
    case command::kSetSpu2IntrHandler:
        result = spu2Handler_;
        spu2Handler_ = a[0];
        return HookOutcome::returned();
    default:
        if (cmd >= command::kUserCommand0 && cmd <= command::kUserCommandF && (cmd & 0xF) == 0) {
            const unsigned index = (cmd - command::kUserCommand0) >> 4;
            if (!user_[index]) return HookOutcome::stop(text("libsdr: no native handler for user command", cmd));
            return user_[index](s, m, cmd, a[0], a[1], result);
        }
        return HookOutcome::stop(text("libsdr: libsd command not replaced:", cmd));
    }
    if (err) return HookOutcome::stop(*err);
    return HookOutcome::returned();
}

HookOutcome Libsdr::callbackInit(ee::EEState& s, runtime::GuestMemory&)
{
    // The original returns -1 when its callback thread already exists; otherwise it asks SDRDRV
    // to start its callback thread (0xE620), clears the handlers and starts an EE thread that
    // serves 0x80000704, returning that thread's id.
    if (!initialized_) return HookOutcome::stop("libsdr: callback init before remote init");
    if (callbacks_) {
        hle::setResult(s, 0xFFFFFFFFu);
        return HookOutcome::returned();
    }
    callbacks_ = true;
    transHandler_[0] = transHandler_[1] = spu2Handler_ = 0;
    log("libsdr: callback init (priority " + std::to_string(hle::argument(s, 0)) + ")");
    hle::setResult(s, kCallbackThreadStandIn);
    return HookOutcome::returned();
}

HookOutcome Libsdr::callbackQuit(ee::EEState& s, runtime::GuestMemory&)
{
    // The original returns -1 without a callback thread; otherwise it clears the handlers, stops
    // SDRDRV's callback thread (0xE630), removes its server and deletes its thread; 0 on success.
    if (!callbacks_) {
        hle::setResult(s, 0xFFFFFFFFu);
        return HookOutcome::returned();
    }
    callbacks_ = false;
    transHandler_[0] = transHandler_[1] = spu2Handler_ = 0;
    hle::setResult(s, 0);
    return HookOutcome::returned();
}

} // namespace p3fes::libsdr
