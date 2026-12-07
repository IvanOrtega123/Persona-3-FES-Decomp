// Native replacement for the EE sound remote library linked into the game (docs/sound-replacement.md).
//
// The game's copy identifies itself as "PsIIlibsdr  3100". On hardware every call becomes a SIF
// RPC to SDRDRV.IRX (server 0x80000701), which calls libsd on the IOP; user commands 0x9000-0x90F0
// go to handlers that other IOP modules register with SDRDRV. Here libsd commands go to the
// native audio::Libsd, and user commands to handlers registered with setUserCommand().
//
// Command numbers and argument layout: public libsdr headers (ps2sdk libsdr-common.h, sdd_com.c),
// confirmed against the game's sceSdRemote at the addresses in docs/sound-replacement.md.
#pragma once

#include "p3fes/audio/libsd.hpp"
#include "p3fes/hle/function_hooks.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <string>

namespace p3fes::libsdr {

namespace command {
constexpr std::uint32_t kInit = 0x8000, kSetParam = 0x8010, kGetParam = 0x8020, kSetSwitch = 0x8030,
                        kGetSwitch = 0x8040, kSetAddr = 0x8050, kGetAddr = 0x8060, kSetCoreAttr = 0x8070,
                        kGetCoreAttr = 0x8080, kSetTransIntrHandler = 0x8160, kSetSpu2IntrHandler = 0x8170,
                        kUserCommand0 = 0x9000, kUserCommandF = 0x90F0;
}

struct LibsdrConfig {
    // Guest words of the library's completion-function setting (the original's sceSdCallBack
    // stores the function and $gp there; init clears both). Per executable; 0 = not cleared.
    std::uint32_t endFunctionWord = 0;
    std::uint32_t endFunctionGpWord = 0;
    std::function<void(const std::string&)> log;
};

class Libsdr {
public:
    // A user command handler gets the command number and the EE buffer the game sends (address
    // and size, the call's 3rd and 4th arguments) and sets the word the IOP would return.
    using UserCommand = std::function<hle::HookOutcome(ee::EEState&, runtime::GuestMemory&, std::uint32_t command,
                                                       std::uint32_t buffer, std::uint32_t size, std::uint32_t& result)>;

    explicit Libsdr(LibsdrConfig config);

    // Entry points. remoteInit(): no arguments, returns 0. remote(): a0 = wait flag (0 = no wait),
    // a1 = command, a2.. = command arguments; returns the IOP's result word. callbackInit():
    // a0 = thread priority. callbackQuit(): no arguments.
    hle::HookOutcome remoteInit(ee::EEState& s, runtime::GuestMemory& m);
    hle::HookOutcome remote(ee::EEState& s, runtime::GuestMemory& m);
    hle::HookOutcome callbackInit(ee::EEState& s, runtime::GuestMemory& m);
    hle::HookOutcome callbackQuit(ee::EEState& s, runtime::GuestMemory& m);

    // index = (command - 0x9000) >> 4, 0-15.
    void setUserCommand(unsigned index, UserCommand handler);

    static hle::HookHandler notReplaced(std::string what);

    [[nodiscard]] audio::Libsd& libsd() noexcept { return libsd_; }
    [[nodiscard]] bool initialized() const noexcept { return initialized_; }
    [[nodiscard]] bool callbacksActive() const noexcept { return callbacks_; }
    [[nodiscard]] const std::map<std::uint32_t, std::uint64_t>& commandCounts() const noexcept { return counts_; }

    // Decision: what callbackInit() returns for the callback thread the original creates, which
    // does not exist natively. Its only caller passes it on to a caller that ignores it.
    static constexpr std::uint32_t kCallbackThreadStandIn = 1;

private:
    hle::HookOutcome dispatch(ee::EEState& s, runtime::GuestMemory& m, std::uint32_t cmd,
                              const std::array<std::uint32_t, 6>& a, std::uint32_t& result);
    void log(const std::string& line) const;

    LibsdrConfig config_;
    audio::Libsd libsd_;
    std::array<UserCommand, 16> user_{};
    std::uint32_t transHandler_[2] = {0, 0}; // EE handlers the game set; never called (no transfers yet)
    std::uint32_t spu2Handler_ = 0;
    bool initialized_ = false;
    bool callbacks_ = false;
    std::map<std::uint32_t, std::uint64_t> counts_;
};

} // namespace p3fes::libsdr
