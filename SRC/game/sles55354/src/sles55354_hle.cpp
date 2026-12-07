#include "p3fes/game/sles55354_hle.hpp"

#include <cstdio>

namespace p3fes::game::sles55354 {

namespace {

std::string at(const char* what, std::uint32_t a)
{
    char b[96];
    std::snprintf(b, sizeof b, "%s at 0x%08X", what, a);
    return b;
}

} // namespace

void bindLibmc2(hle::FunctionHooks& hooks, libmc2::Libmc2& mc)
{
    using libmc2::Libmc2;
    auto bind = [&](std::uint32_t a, const char* name, hle::HookOutcome (Libmc2::*fn)(ee::EEState&, runtime::GuestMemory&)) {
        hooks.add(a, name, [&mc, fn](ee::EEState& s, runtime::GuestMemory& m) { return (mc.*fn)(s, m); });
    };
    auto stopAt = [&](std::uint32_t a, const char* what) { hooks.add(a, what, Libmc2::notReplaced(at(what, a))); };

    // Replaced: the entry points the game calls (call sites in docs/libmc2-replacement.md).
    bind(0x00515328, "libmc2 init", &Libmc2::init);
    bind(0x005155A8, "libmc2 register port", &Libmc2::registerPort);
    bind(0x00515938, "libmc2 get info (request 2)", &Libmc2::getInfo);
    bind(0x005159F8, "libmc2 get entry (request 0xE)", &Libmc2::getEntry);
    bind(0x00515BA8, "libmc2 read file (request 5)", &Libmc2::readFile);
    bind(0x00515F08, "libmc2 write file (request 6)", &Libmc2::writeFile);
    bind(0x00516028, "libmc2 create file (request 7)", &Libmc2::createFile);
    bind(0x00516338, "libmc2 make directory (request 0xB)", &Libmc2::makeDirectory);
    // The internal poll both public check functions (0x00516B40 no-wait, 0x00516B68 wait) call;
    // they stay original code.
    bind(0x00516A98, "libmc2 poll", &Libmc2::poll);

    // Present but not replaced: reaching one stops the run.
    stopAt(0x005154D0, "libmc2 end");
    stopAt(0x00515638, "libmc2 unregister port (Hypothesis)");
    stopAt(0x005156B8, "libmc2 synchronous DBCMAN call (purpose unknown)");
    stopAt(0x00515768, "libmc2 thread setting (purpose unknown)");
    stopAt(0x005157A0, "libmc2 thread setting (purpose unknown)");
    stopAt(0x005157D8, "libmc2 request 3 (format, Hypothesis)");
    stopAt(0x00515888, "libmc2 request 4 (purpose unknown)");
    stopAt(0x00515AF8, "libmc2 request 0x64 (purpose unknown)");
    stopAt(0x00515CC8, "libmc2 request 0x20 (purpose unknown)");
    stopAt(0x00515DE8, "libmc2 request 0x21 (purpose unknown)");
    stopAt(0x00516120, "libmc2 request 8 (purpose unknown)");
    stopAt(0x00516208, "libmc2 request 0xA (purpose unknown)");
    stopAt(0x00516430, "libmc2 request 0xC (purpose unknown)");
    stopAt(0x00516530, "libmc2 request 0xD (purpose unknown)");
    stopAt(0x00516630, "libmc2 request 9 (two paths, purpose unknown)");
    stopAt(0x00516748, "libmc2 request 0xF (purpose unknown)");
    // The library thread never starts (init is replaced); guard its entry anyway.
    stopAt(0x00516838, "libmc2 thread");
}

libsdr::LibsdrConfig libsdrConfig()
{
    libsdr::LibsdrConfig c;
    c.endFunctionWord = 0x00784A08;   // written by 0x00514BE0, cleared by remote init
    c.endFunctionGpWord = 0x00784A0C;
    return c;
}

void bindLibsdr(hle::FunctionHooks& hooks, libsdr::Libsdr& sdr)
{
    using libsdr::Libsdr;
    auto bind = [&](std::uint32_t a, const char* name, hle::HookOutcome (Libsdr::*fn)(ee::EEState&, runtime::GuestMemory&)) {
        hooks.add(a, name, [&sdr, fn](ee::EEState& s, runtime::GuestMemory& m) { return (sdr.*fn)(s, m); });
    };
    // Named by the error string "sceSdRemoteInit() RPC bind error!" in the function.
    bind(0x00514AA8, "libsdr remote init (sceSdRemoteInit)", &Libsdr::remoteInit);
    bind(0x00514C00, "libsdr remote call", &Libsdr::remote);
    bind(0x00514F88, "libsdr callback thread init", &Libsdr::callbackInit);
    bind(0x00515088, "libsdr callback thread quit", &Libsdr::callbackQuit);
    hooks.add(0x00514B58, "libsdr EE-to-IOP transfer", Libsdr::notReplaced(at("libsdr EE-to-IOP transfer", 0x00514B58)));
    // Reached only through the replaced callback init: guard anyway.
    hooks.add(0x005151C0, "libsdr callback thread", Libsdr::notReplaced(at("libsdr callback thread", 0x005151C0)));
    hooks.add(0x00515230, "libsdr callback server function",
              Libsdr::notReplaced(at("libsdr callback server function", 0x00515230)));
}

void bindStandardKit(libsdr::Libsdr& sdr, sk::SoundFoundation& foundation)
{
    sdr.setUserCommand(15, [&foundation](ee::EEState&, runtime::GuestMemory& m, std::uint32_t, std::uint32_t buffer,
                                         std::uint32_t size, std::uint32_t& result) {
        return foundation.command(m, buffer, size, result);
    });
}

void bindSofdec(hle::FunctionHooks& hooks, sofdec::MwPlayer& player)
{
    using sofdec::MwPlayer;
    auto bind = [&](std::uint32_t a, const char* name, hle::HookOutcome (MwPlayer::*fn)(ee::EEState&, runtime::GuestMemory&)) {
        hooks.add(a, name, [&player, fn](ee::EEState& s, runtime::GuestMemory& m) { return (player.*fn)(s, m); });
    };
    // Named by the error strings inside each function ("mwPlyGetCurFrm: handle is invalid." and so
    // on); every one is called only from the game's movie task (H_SfdPlay, 0x0010A8D0-0x0010C0F0)
    // or its start helper 0x001023F0 (call sites in docs/video-playback.md).
    bind(0x0057E8C0, "mwPlyCalcWorkCprmSfd", &MwPlayer::calcWorkCprmSfd);
    bind(0x0057F818, "mwPlyCreateSofdec", &MwPlayer::createSofdec);
    // No string names it; the task calls it with the handle when it tears the player down, after
    // mwPlyReleaseLp (Hypothesis: mwPlyDestroy).
    bind(0x0057FD98, "Sofdec destroy (Hypothesis: mwPlyDestroy)", &MwPlayer::destroy);
    bind(0x005805B8, "mwPlySetFrmSync", &MwPlayer::setFrmSync);
    bind(0x005825B8, "mwPlyStartFname", &MwPlayer::startFname);
    bind(0x005864D0, "mwPlyStartFnameLp", &MwPlayer::startFnameLp);
    bind(0x00586578, "mwPlyReleaseLp", &MwPlayer::releaseLp);
    bind(0x00580770, "mwPlyGetCurFrm", &MwPlayer::getCurFrm);
    bind(0x00581090, "mwPlyRelCurFrm", &MwPlayer::relCurFrm);
    bind(0x00583A80, "mwPlyGetStat", &MwPlayer::getStat);
}

} // namespace p3fes::game::sles55354
