// p3fes-run: runs an EE executable from its entry point on the reference interpreter with the
// kernel HLE, and records what the code needs (docs/boot-harness.md).
//
//   p3fes-run <elf> [--symbols <symbol_addrs.txt>] [--max <instructions>] [--out <dir>]
//             [--cycles-per-vblank <n>] [--argv0 <path>] [--disc <extracted disc dir>]
//             [--bindings sles55354] [--memcard <folder>] [--peek <addr>:<bytes>]...
//             [--gs-dump <instructions>]... [--audio-out <wav>] [--audio-live] [--window]
//             [--no-pace] [--pad-script <file>] [--reference-interpreter] [--quiet]
//             [--decomp native|verify] [--decomp-verify-first <n>] [--decomp-verify-every <n>]
//             [--decomp-stop-on-mismatch]
//
// --peek (repeatable) writes the guest memory range as 32-bit words to the run log at the stop.
// --gs-dump <instructions> (repeatable) writes <out>/gs-<n>/: gsmem.bin (4 MB GS local memory),
// a BMP per buffer the game uploaded colour pixels into, and the displayed framebuffers
// (docs/graphics-compatibility.md).
// --audio-out writes everything the port plays (48 kHz stereo, in guest time) to a WAV file;
// --audio-live also plays it on the default audio device (docs/audio-output.md).
// --window shows the merged GS display picture in a Direct3D 11 window at every vblank
// (docs/graphics-compatibility.md, "Live window"); closing the window stops the run. With the
// window open, the controller and keyboard drive the DualShock 2 in port 0 (docs/input.md) and
// the run is held to real time (50 vblanks per second) unless --no-pace is given; holding Tab
// fast-forwards (no pacing, every 4th frame shown).
// --pad-script <file> presses DualShock 2 buttons at given vblanks, for repeatable runs (docs/input.md).
// GS drawing happens on the GPU (Direct3D 11, docs/graphics-compatibility.md, "GPU renderer");
// the window and --gs-dump read the GPU's local memory back. The run refuses to start without it.
// --reference-interpreter runs every instruction through Interpreter::step() instead of the fast
// interpreter's slices (docs/interpreter.md, "Fast interpreter"); both give the same run.
// --decomp (with --bindings sles55354) binds the game functions rewritten as readable C++
// (docs/native-game-code.md): "native" runs them in place of the original code, "verify" runs
// both for a sample of calls, keeps the original's result and logs every difference.
//
// This is a research instrument, not the game runtime: timing is "one retired instruction = one
// cycle", VBLANK is the only interrupt source, and every hardware register access goes to the
// logging MMIO stub unless a device claims it. It never claims success for anything it does not
// implement: the run stops at the first unimplemented kernel call or instruction and says why.
//
// Outputs in --out (default: current directory): boot-run.json (summary) and boot-run.log.

#include "p3fes/ee/ee_state.hpp"
#include "p3fes/elf/elf32.hpp"
#include "p3fes/game/sles55354_decomp.hpp"
#include "p3fes/game/sles55354_port.hpp"
#include "p3fes/game/sles55354_hle.hpp"
#include "p3fes/hle/function_hooks.hpp"
#include "p3fes/hle/native_functions.hpp"
#include "p3fes/interp/fast_interpreter.hpp"
#include "p3fes/interp/interpreter.hpp"
#include "p3fes/input/dualshock2.hpp"
#include "p3fes/input/pad_script.hpp"
#include "p3fes/iop/pad.hpp"
#include "p3fes/iop/servers.hpp"
#include "p3fes/iop/sif.hpp"
#include "p3fes/iop/virtual_disc.hpp"
#include "p3fes/json/json_writer.hpp"
#include "p3fes/sound/mixer.hpp"
#ifdef _WIN32
#include "p3fes/platform/d3d11_gs.hpp"
#include "p3fes/platform/d3d11_presenter.hpp"
#include "p3fes/platform/windows_input.hpp"
#include "p3fes/platform/wasapi_output.hpp"
#endif
#include "p3fes/render/presenter.hpp"
#include "p3fes/dma/channels.hpp"
#include "p3fes/graphics/gs_core.hpp"
#include "p3fes/graphics/gs_gpu.hpp"
#include "p3fes/graphics/gs_image.hpp"
#include "p3fes/graphics/gs_privileged.hpp"
#include "p3fes/graphics/vif.hpp"
#include "p3fes/kernel/kernel.hpp"
#include "p3fes/kernel/timers.hpp"
#include "p3fes/kernel/syscall_names.hpp"
#include "p3fes/libmc2/libmc2.hpp"
#include "p3fes/libsdr/libsdr.hpp"
#include "p3fes/cri/dtx.hpp"
#include "p3fes/cri/sjrmt.hpp"
#include "p3fes/cri/ps2rna.hpp"
#include "p3fes/cri/sjx.hpp"
#include "p3fes/iop/cdvd_disc.hpp"
#include "p3fes/runtime/elf_loader.hpp"
#include "p3fes/runtime/guest_memory.hpp"
#include "p3fes/symbols/symbol_file.hpp"
#include "p3fes/vu/vu_control.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <cctype>
#include <fstream>
#include <iterator>
#include <optional>
#include <iostream>
#include <map>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_set>
#include <unordered_map>
#include <memory>
#include <vector>

using namespace p3fes;

namespace {

// A movie name as the game gives it to the Sofdec player (Observed: "VOL:P3KOEI.SFD"; a path,
// device or archive prefix is accepted too), looked up case-insensitively in the extracted CVM
// archives (<package>/cvm/<archive>/...) and the disc tree. Decision: the longest trailing part of
// the path that exists wins; the archive the game names is not checked.
// File name (upper case) -> first file of that name in the roots, in the order the recursive
// search below visits them; built once per run, on the first name the path lookup misses.
using MovieNameIndex = std::unordered_map<std::string, std::filesystem::path>;

std::optional<std::vector<std::uint8_t>> openMovieFile(const std::filesystem::path& discDir, const std::string& guestName,
                                                       std::optional<MovieNameIndex>& index)
{
    if (discDir.empty()) return std::nullopt;
    std::string name = guestName;
    if (auto colon = name.rfind(':'); colon != std::string::npos) name = name.substr(colon + 1);
    if (auto semi = name.find(';'); semi != std::string::npos) name = name.substr(0, semi);
    std::vector<std::string> parts;
    std::string cur;
    for (char c : name) {
        if (c == '\\' || c == '/') {
            if (!cur.empty()) parts.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        }
    }
    if (!cur.empty()) parts.push_back(cur);
    auto upper = [](std::string v) {
        for (char& c : v) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return v;
    };
    auto lookup = [&](std::filesystem::path dir, std::size_t from) -> std::optional<std::filesystem::path> {
        std::error_code ec;
        for (std::size_t i = from; i < parts.size(); ++i) {
            bool found = false;
            for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
                if (upper(e.path().filename().string()) == parts[i]) {
                    dir = e.path();
                    found = true;
                    break;
                }
            }
            if (!found) return std::nullopt;
        }
        return std::filesystem::is_regular_file(dir, ec) ? std::optional(dir) : std::nullopt;
    };
    std::vector<std::filesystem::path> roots;
    std::error_code ec;
    const auto cvm = discDir.parent_path() / "cvm";
    for (const auto& e : std::filesystem::directory_iterator(cvm, ec))
        if (e.is_directory()) roots.push_back(e.path());
    roots.push_back(discDir);
    auto read = [](const std::filesystem::path& path) {
        std::ifstream f(path, std::ios::binary | std::ios::ate);
        std::vector<std::uint8_t> bytes;
        if (!f) return bytes;
        bytes.resize(static_cast<std::size_t>(f.tellg()));
        f.seekg(0);
        f.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        bytes.resize(static_cast<std::size_t>(f.gcount()));
        return bytes;
    };
    for (std::size_t from = 0; from < parts.size(); ++from)
        for (const auto& root : roots)
            if (auto path = lookup(root, from)) return read(*path);
    // The game names movies relative to a CRI volume it set up before ("VOL:P3KOEI.SFD", Observed),
    // so the directory is not in the name. Decision: the first file of that name in the
    // archives wins (every SFD name is unique in DATA.CVM).
    if (parts.empty()) return std::nullopt;
    if (!index) {
        index.emplace();
        for (const auto& root : roots)
            for (const auto& e : std::filesystem::recursive_directory_iterator(root, ec))
                if (e.is_regular_file()) index->try_emplace(upper(e.path().filename().string()), e.path());
    }
    if (auto it = index->find(parts.back()); it != index->end()) return read(it->second);
    return std::nullopt;
}

// Guest time of a cycle count: this harness counts one retired instruction as one cycle of the
// 294.912 MHz EE.
double guestSeconds(std::uint64_t cycles) { return static_cast<double>(cycles) / 294'912'000.0; }

std::string hex32(std::uint32_t v)
{
    char b[16];
    std::snprintf(b, sizeof b, "0x%08X", v);
    return b;
}

struct Options {
    std::filesystem::path elf;
    std::filesystem::path symbols;
    std::filesystem::path disc; // extracted disc tree (P3FES-Extracted/disc); empty: no disc
    std::filesystem::path out = ".";
    std::uint64_t maxInstructions = 200'000'000;
    // PAL field rate 50 Hz at the EE clock of 294.912 MHz (EE User's Manual): 5,898,240 cycles.
    std::uint64_t cyclesPerVblank = 5'898'240;
    std::string argv0 = "cdrom0:\\SLES_553.54;1";
    std::string bindings;           // native replacements to bind: "sles55354" or empty (none)
    std::filesystem::path memcard;  // folder of the memory card in slot 1; empty: no card
    bool quiet = false;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> peeks; // --peek address, byte count
    std::vector<std::uint64_t> gsDumps;                           // --gs-dump instruction counts
    std::filesystem::path audioOut; // --audio-out: WAV capture of everything the port plays
    bool audioLive = false;         // --audio-live: also play it on the default audio device
    bool window = false;            // --window: show the GS display picture live
    bool noPace = false;            // --no-pace: let a windowed run go faster than real time
    std::filesystem::path padScript; // --pad-script: scripted DualShock 2 presses by vblank
    bool referenceInterpreter = false; // --reference-interpreter: one Interpreter::step() per loop
    hle::NativeMode decomp = hle::NativeMode::Off; // --decomp: readable C++ game functions
    hle::VerifyPolicy decompVerify;                // --decomp-verify-*: which calls verify mode compares
    std::filesystem::path profile;                 // --profile: sampled guest instructions per PC, as CSV
    std::filesystem::path callCounts;              // --call-counts: entries per function start, as CSV
};

struct MmioKey {
    std::uint32_t paddr;
    std::uint8_t size;
    bool write;
    bool operator<(const MmioKey& o) const { return std::tie(paddr, size, write) < std::tie(o.paddr, o.size, o.write); }
};
struct MmioStat {
    std::uint64_t count = 0;
    std::uint32_t firstPc = 0;
    std::uint64_t firstInstruction = 0;
    std::uint64_t lastValue = 0;
    std::string device;
};

class Harness {
public:
    explicit Harness(Options o) : opt_(std::move(o)) {}

    int run();

private:
    void log(const std::string& line)
    {
        logFile_ << line << '\n';
        if (!opt_.quiet) std::cout << line << '\n';
    }
    std::string where(std::uint32_t pc) const { return hex32(pc) + " " + symbols_.describe(pc); }
    void notePc(const ee::EEState& s);
    bool runNested(ee::EEState& state, std::uint32_t returnAddress);
    // Guest code run for the readable C++ functions (docs/native-game-code.md).
    std::string runGuest(ee::EEState& state, std::uint32_t returnAddress, hle::GuestRunKind kind);
    std::uint64_t instructionsToNextTimedEvent(std::uint64_t now) const;
    void raiseTimedInterrupts(std::uint64_t now);
    std::uint64_t instructionsToNextEvent(std::uint64_t now) const;
    void writeReport(const std::string& stopReason, const std::string& stopDetail);
    static interp::Environment environment()
    {
        interp::Environment env;
        env.vu0ControlWrite = vu::controlWrite;
        return env;
    }

    Options opt_;
    std::ofstream logFile_;
    runtime::GuestMemory memory_;
    symbols::SymbolTable symbols_;
    std::unordered_set<std::uint32_t> functionStarts_;
    std::unordered_set<std::uint32_t> entered_;
    // --profile: sampled guest time per PC. Slices are cut to kProfileStride instructions and each
    // slice's instructions are counted at the PC where it ends (a sample every ~1,000 instructions).
    static constexpr std::uint64_t kProfileStride = 1009;
    std::unordered_map<std::uint32_t, std::pair<std::uint64_t, std::uint64_t>> profile_;
    void writeProfile();
    // --call-counts: entries per function start. Counting keeps every function start a
    // fast-interpreter stop, so every call ends a slice and passes notePc (many extra slices:
    // a run with it takes longer). Nested runs (interrupt handlers, kernel callbacks, guest
    // calls the readable C++ makes) count like the main loop.
    std::unordered_map<std::uint32_t, std::uint64_t> callCounts_;
    void writeCallCounts();
    std::vector<std::pair<std::uint32_t, std::uint64_t>> firstEntries_;
    std::map<MmioKey, MmioStat> mmio_;
    std::array<std::uint32_t, 64> ring_{};
    std::size_t ringPos_ = 0;
    // Fast interpreter (docs/interpreter.md): decode cache shared by the main and nested loops.
    std::unique_ptr<interp::CodeCache> codeCache_;
    std::unordered_set<std::uint32_t> keepStops_; // stop addresses that are not just function starts
    std::uint64_t slices_ = 0;
    std::uint64_t fastPath_ = 0;
    std::uint64_t referencePath_ = 0;
    const ee::EEState* executing_ = nullptr;
    std::unique_ptr<kernel::Kernel> kernel_;
    std::unique_ptr<iop::Sif> sif_;
    std::shared_ptr<kernel::Timers> timers_;
    std::size_t nextGsDump_ = 0;
    void dumpGs();
    std::shared_ptr<graphics::GsPrivileged> gs_;
    // GS drawing core, GIF and VIF1 fed by DMA channels 1/2 and the scratchpad channels 8/9
    // (docs/graphics-compatibility.md, docs/dma.md).
    std::unique_ptr<graphics::GsCore> gsCore_;
    std::shared_ptr<graphics::GifUnit> gif_;
    std::shared_ptr<graphics::Vif1> vif1_;
    std::vector<std::shared_ptr<dma::DmaChannel>> dmaChannels_;
    iop::VirtualDisc disc_;
    std::optional<iop::DiscSectors> sectors_;
    // HLE IOP memory for iopheap allocations: an HLE choice, see docs/iop-hle.md.
    iop::IopHeap iopHeap_{0x00100000u, 0x001F0000u};
    std::shared_ptr<iop::LoadFileServer> loadfile_;
    std::shared_ptr<iop::PadManager> pad_;
    hle::FunctionHooks hooks_;
    std::unique_ptr<hle::NativeFunctions> decomp_; // --decomp: readable C++ game functions
    std::unique_ptr<libmc2::Libmc2> libmc2_;
    std::unique_ptr<libsdr::Libsdr> libsdr_;
    std::unique_ptr<sk::SoundFoundation> skFoundation_;
    // Native audio output (docs/audio-output.md): one mixer, clocked by guest time at each vblank.
    std::unique_ptr<sound::Mixer> mixer_;
    std::unique_ptr<sound::WavWriter> wav_;
    std::unique_ptr<sound::AudioDevice> audioDevice_;
    std::unique_ptr<render::FramePresenter> presenter_;
    bool windowClosed_ = false;
    void presentFrame();
    // Controller (docs/input.md): live host input with the window, and/or a pad script.
    std::unique_ptr<input::InputSource> input_;
    std::optional<input::PadScript> padScript_;
    std::uint16_t padButtons_ = 0; // last buttons sent to the pad manager
    std::uint64_t padChanges_ = 0; // times they changed
    void updatePad();
    // Real-time pacing of a windowed run: vblank n is not presented before paceStart_ + n / 50 s.
    std::optional<std::chrono::steady_clock::time_point> paceStart_;
    std::uint64_t paceVblanks_ = 0;
    // Tab held in the window: no real-time pacing, and only every 4th vblank is presented.
    bool fastForward_ = false;
    std::uint64_t fastForwardChanges_ = 0;
    void pace();
    // The GS renderer; gsCore_->memory() is its local memory as last read back.
    std::unique_ptr<graphics::GsGpu> gpu_;
    std::string gpuAdapter_;
    const graphics::GsLocalMemory& gpuReadback();
    std::unique_ptr<sofdec::MwPlayer> sofdec_;
    std::shared_ptr<cri::DtxServer> criDtx_;
    std::unique_ptr<cri::Sjrmt> criSjrmt_;
    std::unique_ptr<cri::Ps2rnaIop> criRna_;
    cri::StreamJoints criJoints_;
    std::unique_ptr<cri::SjxIop> criSjx_;
    std::optional<std::string> iopError_;
    ee::EEState cpu_{};
    std::uint64_t nextVblankStart_ = 0;
    std::uint64_t nextVblankEnd_ = 0;
    std::uint64_t vblanks_ = 0;
    std::uint64_t idleSkips_ = 0;
    std::uint32_t entry_ = 0;
    std::string ttyLine_;
};

void Harness::notePc(const ee::EEState& s)
{
    ring_[ringPos_++ % ring_.size()] = s.pc;
    if (functionStarts_.count(s.pc) != 0) {
        if (!opt_.callCounts.empty()) ++callCounts_[s.pc]; // every entry passes here (slices stop at it)
        if (entered_.insert(s.pc).second) {
            firstEntries_.emplace_back(s.pc, s.retired);
            logFile_ << "enter " << where(s.pc) << " @" << s.retired << '\n';
            // Entered once: without --call-counts notePc has nothing more to do there, so slices
            // need not stop for it; counting needs every entry to pass notePc.
            if (codeCache_ && keepStops_.count(s.pc) == 0 && opt_.callCounts.empty())
                codeCache_->removeStop(s.pc);
        }
    }
}

// Instructions the fast interpreter may run before the run loop has to look at the machine again:
// up to the next VBLANK edge, timer interrupt, GS dump or the instruction limit, so every timed
// event happens at the same retired count as with one Interpreter::step() per loop.
std::uint64_t Harness::instructionsToNextEvent(std::uint64_t now) const
{
    if (opt_.referenceInterpreter || sif_->rebooting()) return 1; // the SIF reboot counts loop passes
    return instructionsToNextTimedEvent(now);
}

std::uint64_t Harness::instructionsToNextTimedEvent(std::uint64_t now) const
{
    std::uint64_t next = std::min(opt_.maxInstructions, nextVblankStart_);
    if (nextVblankEnd_ != 0) next = std::min(next, nextVblankEnd_);
    if (const auto t = timers_->nextInterrupt(now)) next = std::min(next, *t);
    if (nextGsDump_ < opt_.gsDumps.size()) next = std::min(next, opt_.gsDumps[nextGsDump_]);
    return next > now ? next - now : 1;
}

void Harness::raiseTimedInterrupts(std::uint64_t now)
{
    timers_->advance(now);
    while (now >= nextVblankStart_) {
        kernel_->intc().raise(kernel::IntcVblankStart);
        if (gs_) gs_->vblankStart(); // CSR VSINT and the interlaced FIELD bit
        if (gif_) gif_->runPath3();  // a frame's time has passed: an unmasked PATH3 has sent what it held
        if (presenter_ && (!fastForward_ || vblanks_ % 4 == 0)) presentFrame();
        if (presenter_ && paceStart_) pace();
        if (pad_) {
            updatePad();
            pad_->vblank(memory_); // the IOP pad manager refreshes the pad areas once per frame
        }
        if (mixer_) mixer_->advanceTo(guestSeconds(nextVblankStart_));
        nextVblankEnd_ = nextVblankStart_ + opt_.cyclesPerVblank / 13; // placeholder blanking length
        nextVblankStart_ += opt_.cyclesPerVblank;
        ++vblanks_;
    }
    if (nextVblankEnd_ != 0 && now >= nextVblankEnd_) {
        kernel_->intc().raise(kernel::IntcVblankEnd);
        nextVblankEnd_ = 0;
        // CRI's IOP main thread ticks once per vblank end (docs/cri-adx-replacement.md).
        if (criRna_ && !iopError_) iopError_ = criRna_->vblank(guestSeconds(now));
        // SKSOUND's 240 Hz tick runs the native SE sequencer (docs/sound-replacement.md).
        if (skFoundation_) skFoundation_->advance(guestSeconds(now));
    }
}

bool Harness::runNested(ee::EEState& state, std::uint32_t returnAddress)
{
    const ee::EEState* saved = executing_;
    executing_ = &state;
    interp::Interpreter in(state, memory_, environment());
    interp::FastInterpreter fast(state, memory_, *codeCache_, environment());
    fast.setExtraStop(returnAddress);
    fast.setTrace(ring_, &ringPos_);
    constexpr std::uint64_t kLimit = 50'000'000;
    const std::uint64_t start = state.retired;
    bool ok = false;
    while (state.retired - start < kLimit) {
        if (state.pc == returnAddress && state.inDelaySlot == 0) {
            ok = true;
            break;
        }
        notePc(state);
        if (!hooks_.empty()) {
            hle::HookOutcome ho;
            if (const auto* h = hooks_.run(state, memory_, ho); h != nullptr && ho.action != hle::HookOutcome::Action::Decline) {
                if (ho.action != hle::HookOutcome::Action::Stop) continue;
                log("interrupt handler: native replacement " + h->name + " stopped: " + ho.detail);
                break;
            }
        }
        const auto r = opt_.referenceInterpreter ? in.step() : fast.run(kLimit - (state.retired - start)).result;
        if (r.ok()) continue;
        if (r.reason == interp::StopReason::Exception && r.exception == ee::ExcCode::Sys) {
            const auto k = kernel_->syscall(state, true);
            if (k.action == kernel::Action::Continue) continue;
            log("interrupt handler: kernel call stopped: " + k.detail + " at " + where(r.pc));
            break;
        }
        log(std::string("interrupt handler stopped: ") + r.detail + " at " + where(r.pc) + ", address " + hex32(r.badVAddr));
        break;
    }
    fastPath_ += fast.fastPathCount();
    referencePath_ += fast.referenceCount();
    executing_ = saved;
    return ok;
}

// Runs guest code for the readable C++ functions (docs/native-game-code.md) until `returnAddress`.
// NativeCall: a call the C++ makes in --decomp native; kernel calls are served as in an interrupt
// handler. ShadowCall: a call the C++ makes while being verified; its effects are discarded, so
// it refuses kernel calls and records no first entries. Reference: the original function being
// verified; it refuses kernel calls and stops at the next timed event, so a verify run takes the
// same path as a run without native code (the verifier then lets the original run normally).
std::string Harness::runGuest(ee::EEState& state, std::uint32_t returnAddress, hle::GuestRunKind kind)
{
    const bool shadow = kind == hle::GuestRunKind::ShadowCall;
    const bool reference = kind == hle::GuestRunKind::Reference;
    if (reference && sif_->rebooting()) return "the IOP is rebooting";
    const std::uint64_t limit = reference ? instructionsToNextTimedEvent(state.retired) : 50'000'000;
    const ee::EEState* saved = executing_;
    executing_ = &state;
    interp::Interpreter in(state, memory_, environment());
    interp::FastInterpreter fast(state, memory_, *codeCache_, environment());
    fast.setExtraStop(returnAddress);
    if (!shadow) fast.setTrace(ring_, &ringPos_);
    const std::uint64_t start = state.retired;
    // The run ends where the function returns to its caller: the return address with the entry's
    // $sp. A recursive call (a RenderWare iterator calling the same callback) returns to the same
    // address with a lower $sp first.
    const std::uint32_t entrySp = state.r(29).u32(0);
    std::string failure;
    while (true) {
        if (state.pc == returnAddress && state.inDelaySlot == 0) {
            if (state.r(29).u32(0) >= entrySp) break;
            const auto r = in.step(); // past the inner return
            if (r.ok()) continue;
            failure = std::string(r.detail) + " at " + where(r.pc);
            break;
        }
        const std::uint64_t used = state.retired - start;
        if (used >= limit) {
            failure = reference ? "a timed event comes first" : "instruction limit";
            break;
        }
        if (!shadow) notePc(state);
        // A library replacement (libmc2, Sofdec, ...) changes host state that a discarded or
        // abandoned run cannot take back: verification gives up before reaching one.
        if (kind != hle::GuestRunKind::NativeCall && state.inDelaySlot == 0 && hooks_.find(state.pc) != nullptr &&
            !(decomp_ && decomp_->owns(state.pc))) {
            failure = "reaches the native replacement at " + where(state.pc);
            break;
        }
        hle::HookOutcome ho;
        const hle::Hook* h = nullptr;
        try {
            h = hooks_.run(state, memory_, ho);
        } catch (const std::exception& e) {
            failure = e.what();
            break;
        }
        if (h != nullptr && ho.action != hle::HookOutcome::Action::Decline) {
            if (ho.action == hle::HookOutcome::Action::Stop) {
                failure = h->name + ": " + ho.detail;
                break;
            }
            continue;
        }
        const auto r = opt_.referenceInterpreter ? in.step() : fast.run(limit - used).result;
        if (r.ok()) continue;
        if (r.reason == interp::StopReason::Exception && r.exception == ee::ExcCode::Sys) {
            if (kind != hle::GuestRunKind::NativeCall) {
                failure = "kernel call at " + where(r.pc);
                break;
            }
            const auto k = kernel_->syscall(state, true);
            if (k.action == kernel::Action::Continue) continue;
            failure = "kernel call stopped: " + k.detail + " at " + where(r.pc);
            break;
        }
        failure = std::string(r.detail) + " at " + where(r.pc);
        break;
    }
    fastPath_ += fast.fastPathCount();
    referencePath_ += fast.referenceCount();
    executing_ = saved;
    return failure;
}

int Harness::run()
{
    std::filesystem::create_directories(opt_.out);
    logFile_.open(opt_.out / "boot-run.log", std::ios::trunc);
    if (!logFile_) throw std::runtime_error("cannot write " + (opt_.out / "boot-run.log").string());

    if (!opt_.symbols.empty()) {
        symbols_ = symbols::SymbolTable::load(opt_.symbols);
        for (const auto& [a, n] : symbols_.all()) functionStarts_.insert(a);
    }

    const auto loaded = runtime::loadElfFile(memory_, opt_.elf);
    entry_ = loaded.entry;
    log("loaded " + opt_.elf.string() + ", entry " + hex32(entry_));

    // MMIO nobody claims: count every distinct (address, size, direction), remember the first PC.
    memory_.defaultMmio().setSink([this](const runtime::MmioEvent& e) {
        auto& st = mmio_[{e.where.paddr, e.where.size, e.access == runtime::AccessType::Write}];
        if (st.count++ == 0 && executing_ != nullptr) {
            st.firstPc = executing_->pc;
            st.firstInstruction = executing_->retired;
            st.device = e.device;
            logFile_ << (e.access == runtime::AccessType::Write ? "mmio W " : "mmio R ") << hex32(e.where.paddr) << "/"
                     << int(e.where.size) << " = " << hex32(static_cast<std::uint32_t>(e.value.lo)) << " first at "
                     << where(executing_->pc) << '\n';
        }
        st.lastValue = e.value.lo;
    });

    kernel::KernelConfig kc;
    kc.arguments = {opt_.argv0};
    kc.log = [this](const std::string& l) { log("kernel: " + l); };
    kc.gsPutImr = [this](std::uint64_t imr) {
        if (gs_) gs_->setImr(imr);
    };
    kc.tty = [this](const std::string& t) {
        ttyLine_ += t;
        for (auto nl = ttyLine_.find('\n'); nl != std::string::npos; nl = ttyLine_.find('\n')) {
            log("tty: " + ttyLine_.substr(0, nl));
            ttyLine_.erase(0, nl + 1);
        }
    };
    kernel_ = std::make_unique<kernel::Kernel>(memory_, kc);
    kernel_->install();
    timers_ = std::make_shared<kernel::Timers>(kernel_->intc(), [this] { return executing_->retired; });
    memory_.mapMmio(kernel::kTimerBase, kernel::kTimerRegionSize, timers_);
    gs_ = std::make_shared<graphics::GsPrivileged>(kernel_->intc());
    memory_.mapMmio(graphics::kGsPrivBase, graphics::kGsPrivSize, gs_);
    gsCore_ = std::make_unique<graphics::GsCore>(gs_.get());
    gif_ = std::make_shared<graphics::GifUnit>(*gsCore_);
    memory_.mapMmio(graphics::kGifRegBase, graphics::kGifRegSize, gif_);
    vif1_ = std::make_shared<graphics::Vif1>(*gif_);
    memory_.mapMmio(graphics::kVif1RegBase, graphics::kVif1RegSize, vif1_);
    memory_.mapMmio(graphics::kVif1FifoBase, graphics::kVif1FifoSize, std::make_shared<graphics::Vif1::Fifo>(*vif1_));
    for (const auto& [ch, sink] : std::initializer_list<std::pair<unsigned, dma::ChannelSink*>>{
             {dma::ChVif1, vif1_.get()}, {dma::ChGif, gif_.get()}, {dma::ChFromSpr, nullptr}, {dma::ChToSpr, nullptr}}) {
        dmaChannels_.push_back(std::make_shared<dma::DmaChannel>(ch, memory_, kernel_->dmac(), sink));
        memory_.mapMmio(dma::kChannelBase[ch], dma::kChannelRegionSize, dmaChannels_.back());
    }
    iop::SifConfig sc;
    sc.log = [this](const std::string& l) { log("sif: " + l); };
    sif_ = std::make_unique<iop::Sif>(memory_, kernel_->dmac(), sc);
    sif_->install();
    kernel_->setSif(sif_.get());
    if (!opt_.disc.empty()) disc_ = iop::VirtualDisc(opt_.disc);
    sif_->registerServer(iop::kServerIopHeap, std::make_shared<iop::IopHeapServer>(iopHeap_, sif_->iopRam(), disc_));
    loadfile_ = std::make_shared<iop::LoadFileServer>(sif_->iopRam(), disc_, [this](const std::string& l) { log("sif: " + l); });
    sif_->registerServer(iop::kServerLoadFile, loadfile_);
    for (const auto id : {iop::kServerCdInit, iop::kServerCdDiskReady, iop::kServerCdDiskReady2})
        sif_->registerServer(id, std::make_shared<iop::CdvdStatusServer>(id));
    sif_->registerServer(iop::kServerCdSCmd, std::make_shared<iop::CdvdSCmdServer>());
    // Sector map of the extracted package: <package>/sectors, next to the --disc directory.
    if (!opt_.disc.empty()) {
        std::string why;
        auto discDir = std::filesystem::path(opt_.disc);
        if (!discDir.has_filename()) discDir = discDir.parent_path(); // "…/disc/"
        sectors_ = iop::DiscSectors::open(discDir.parent_path(), why);
        if (!sectors_) log("disc: " + why);
    }
    sif_->registerServer(iop::kServerCdSearchFile,
                         std::make_shared<iop::CdSearchFileServer>(sectors_ ? &*sectors_ : nullptr,
                                                                   [this](const std::string& l) { log(l); }));
    sif_->registerServer(iop::kServerCdNCmd,
                         std::make_shared<iop::CdNCmdServer>(sectors_ ? &*sectors_ : nullptr,
                                                             [this](const std::string& l) { log(l); }));
    pad_ = std::make_shared<iop::PadManager>(iop::kServerPad1);
    sif_->registerServer(iop::kServerPad1, pad_);
    sif_->registerServer(iop::kServerPad2, std::make_shared<iop::PadManager>(iop::kServerPad2));
    sif_->registerServer(iop::kServerDbcman, std::make_shared<iop::DbcmanServer>());
    for (const auto id : iop::kServerDbcmanExtra) sif_->registerServer(id, std::make_shared<iop::DbcmanServer>(id));
    // CRI_ADXI.IRX's transfer server (docs/cri-adx-replacement.md).
    criDtx_ = std::make_shared<cri::DtxServer>(*sif_, memory_, [this](const std::string& l) { log(l); });
    sif_->registerServer(cri::kServerDtx, criDtx_);
    criSjrmt_ = std::make_unique<cri::Sjrmt>(*criDtx_, criJoints_, [this](const std::string& l) { log(l); });
    // PS2RNA players play into the host mixer (docs/audio-output.md); mixer_ is created below and
    // only used once a player starts.
    cri::PcmOutput rnaOut;
    rnaOut.iopRam = std::span<const std::uint8_t>(sif_->iopRam());
    rnaOut.open = [this](const std::string& name, unsigned channels, std::uint32_t rate) {
        log("audio: open '" + name + "', " + std::to_string(channels) + " channel(s) at " + std::to_string(rate) + " Hz");
        return mixer_->open(name, channels, rate);
    };
    criRna_ = std::make_unique<cri::Ps2rnaIop>(*criDtx_, criJoints_, [this](const std::string& l) { log(l); },
                                               std::move(rnaOut));
    criSjx_ = std::make_unique<cri::SjxIop>(*criDtx_, criJoints_, [this](const std::string& l) { log(l); });
    sif_->setDataListener([this](std::uint32_t dst, std::uint32_t size) { return criDtx_->onIopData(dst, size); });

    // Audio output (docs/audio-output.md). The mixer always runs; where it goes is optional.
    mixer_ = std::make_unique<sound::Mixer>();
    if (!opt_.audioOut.empty()) {
        wav_ = std::make_unique<sound::WavWriter>(opt_.audioOut.string());
        if (!wav_->ok()) throw std::runtime_error("cannot write " + opt_.audioOut.string());
        mixer_->addSink([this](std::span<const std::int16_t> s) { wav_->write(s); });
    }
    if (!opt_.padScript.empty()) {
        std::ifstream f(opt_.padScript, std::ios::binary);
        if (!f) throw std::runtime_error("cannot read " + opt_.padScript.string());
        const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        padScript_.emplace();
        std::string why;
        if (!padScript_->parse(text, &why)) throw std::runtime_error(opt_.padScript.string() + ": " + why);
        log("input: pad script " + opt_.padScript.string() + ", " + std::to_string(padScript_->presses().size()) +
            " press(es)");
    }
    if (opt_.window) {
#ifdef _WIN32
        std::string why;
        presenter_ = platform::openD3d11Window("P3FES Native (p3fes-run)", 960, 720, &why);
        if (!presenter_) log("graphics: no live window: " + why);
        else {
            input_ = platform::openWindowsInput();
            log(std::string("input: ") + input_->describe() + " (docs/input.md for the layout)");
            if (!opt_.noPace) paceStart_ = std::chrono::steady_clock::now();
        }
#else
        log("graphics: no live window backend on this platform");
#endif
    }
    {
#ifdef _WIN32
        std::string why;
        platform::D3d11GsInfo info;
        gpu_ = platform::openD3d11Gs(false, &why, &info);
        if (!gpu_) throw std::runtime_error("no GPU renderer: " + why);
        gpuAdapter_ = info.adapter + (info.rasterizerOrdered ? "" : " (no rasterizer-ordered views: one draw per primitive)") +
                      (info.exactDivision ? "" : " (no double division: edges and texel picks may differ by an ulp)");
        gpu_->uploadAll(gsCore_->memory());
        gsCore_->setGpu(gpu_.get());
        log("graphics: GPU renderer on " + gpuAdapter_);
#else
        throw std::runtime_error("no GPU renderer backend on this platform");
#endif
    }
    if (opt_.audioLive) {
#ifdef _WIN32
        std::string why;
        audioDevice_ = platform::openWasapiOutput(&why);
        if (audioDevice_) mixer_->addSink([this](std::span<const std::int16_t> s) { audioDevice_->submit(s); });
        else log("audio: no live output: " + why);
#else
        log("audio: no live output backend on this platform");
#endif
    }

    // Native replacements of EE libraries linked into the executable (docs/function-replacement.md).
    if (opt_.bindings == "sles55354") {
        libmc2::Libmc2Config mc;
        if (!opt_.memcard.empty()) {
            std::filesystem::create_directories(opt_.memcard);
            mc.slot1 = opt_.memcard;
        }
        mc.log = [this](const std::string& l) { log(l); };
        libmc2_ = std::make_unique<libmc2::Libmc2>(std::move(mc));
        game::sles55354::bindLibmc2(hooks_, *libmc2_);
        auto sdr = game::sles55354::libsdrConfig();
        sdr.log = [this](const std::string& l) { log(l); };
        libsdr_ = std::make_unique<libsdr::Libsdr>(std::move(sdr));
        game::sles55354::bindLibsdr(hooks_, *libsdr_);
        skFoundation_ = std::make_unique<sk::SoundFoundation>(libsdr_->libsd(), [this](const std::string& l) { log(l); },
                                                              std::span<const std::uint8_t>(sif_->iopRam()));
        skFoundation_->setModuleArgs([this](std::string_view file) -> std::optional<std::string> {
            // The first load of a module is the resident one (Decision: a second load of the same
            // library is assumed to fail to register, so its arguments do not count).
            for (const auto& mod : loadfile_->modules())
                if (mod.found && mod.source.find(file) != std::string::npos) return mod.args;
            return std::nullopt;
        });
        game::sles55354::bindStandardKit(*libsdr_, *skFoundation_);
        sofdec::MwPlayerConfig mw;
        auto discDir = std::filesystem::path(opt_.disc);
        if (!discDir.empty() && !discDir.has_filename()) discDir = discDir.parent_path();
        mw.openFile = [discDir, index = std::make_shared<std::optional<MovieNameIndex>>()](const std::string& name) {
            return openMovieFile(discDir, name, *index);
        };
        // Guest time: one retired instruction is one cycle of the 294.912 MHz EE (this harness's timing).
        mw.guestSeconds = [this] { return static_cast<double>(executing_->retired) / 294'912'000.0; };
        mw.log = [this](const std::string& l) { log(l); };
        mw.openAudio = [this](const std::string& name, unsigned channels, std::uint32_t rate) {
            log("audio: open '" + name + "', " + std::to_string(channels) + " channel(s) at " + std::to_string(rate) + " Hz");
            return mixer_->open(name, channels, rate);
        };
        sofdec_ = std::make_unique<sofdec::MwPlayer>(std::move(mw));
        game::sles55354::bindSofdec(hooks_, *sofdec_);
        if (opt_.decomp != hle::NativeMode::Off) {
            decomp_ = std::make_unique<hle::NativeFunctions>(
                opt_.decomp, opt_.decompVerify,
                [this](ee::EEState& s, std::uint32_t ret, hle::GuestRunKind kind) { return runGuest(s, ret, kind); },
                [this](const std::string& l) { log(l); });
            game::sles55354::addDecompFunctions(*decomp_);
            const std::size_t handWritten = decomp_->size();
            const std::size_t converted = game::sles55354::addPortedFunctions(*decomp_);
            decomp_->bind(hooks_);
            log(std::string("decomp: ") + std::to_string(decomp_->size()) + " readable C++ game functions bound (" +
                std::to_string(handWritten) + " written by hand, " + std::to_string(converted) +
                " converted from the upstream decompilation; " +
                (opt_.decomp == hle::NativeMode::Native ? "native" : "verify") + ")");
        }
        log("bound " + std::to_string(hooks_.all().size()) + " native replacements for SLES-55354");
    } else if (!opt_.bindings.empty()) {
        throw std::invalid_argument("unknown bindings " + opt_.bindings);
    }
    if (opt_.decomp != hle::NativeMode::Off && !decomp_) throw std::invalid_argument("--decomp needs --bindings sles55354");

    // The state the EE kernel leaves for a program started by ExecPS2: kernel mode, COP0-2 usable,
    // INTC/DMAC lines unmasked, interrupts off until the program's own `ei`. Assumed, see
    // docs/boot-harness.md.
    ee::resetPowerOn(cpu_, entry_);
    cpu_.cop0[ee::Cop0Reg::Status] =
        ee::status::CU0 | ee::status::CU1 | ee::status::CU2 | ee::status::IM2 | ee::status::IM3 | ee::status::IE;

    nextVblankStart_ = opt_.cyclesPerVblank;
    executing_ = &cpu_;
    interp::Interpreter in(cpu_, memory_, environment());
    // Slices stop wherever the loop below does something per instruction: function starts
    // (notePc), native replacements, and the kernel callback return address.
    codeCache_ = std::make_unique<interp::CodeCache>(memory_);
    keepStops_.insert(kernel::Kernel::kCallbackReturn);
    for (const auto& [address, hook] : hooks_.all()) keepStops_.insert(address);
    for (const auto a : functionStarts_) codeCache_->addStop(a);
    for (const auto a : keepStops_) codeCache_->addStop(a);
    interp::FastInterpreter fast(cpu_, memory_, *codeCache_, environment());
    fast.setTrace(ring_, &ringPos_);
    kernel_->setGuestCaller([this](ee::EEState& s, std::uint32_t ret) { return runNested(s, ret); });

    std::string stopReason = "instruction limit";
    std::string stopDetail;
    const auto t0 = std::chrono::steady_clock::now();
    bool idle = false;

    while (cpu_.retired < opt_.maxInstructions) {
        raiseTimedInterrupts(cpu_.retired);
        while (nextGsDump_ < opt_.gsDumps.size() && cpu_.retired >= opt_.gsDumps[nextGsDump_]) {
            dumpGs();
            ++nextGsDump_;
        }
        sif_->pump();
        if (windowClosed_) {
            stopReason = "window closed";
            break;
        }
        if (timers_->unsupported()) {
            stopReason = "timers";
            stopDetail = *timers_->unsupported();
            break;
        }
        if (sif_->blocked()) {
            stopReason = "iop";
            stopDetail = *sif_->blocked();
            break;
        }
        if (iopError_) {
            stopReason = "iop";
            stopDetail = *iopError_;
            break;
        }
        if (idle || kernel_->interruptPending(cpu_)) {
            const auto r = kernel_->deliverInterrupts(cpu_);
            if (r.action == kernel::Action::Unimplemented) {
                stopReason = "interrupt";
                stopDetail = r.detail;
                break;
            }
            idle = r.action == kernel::Action::Idle;
            if (idle) {
                // Nothing runs until the next timed interrupt: skip the time.
                std::uint64_t next = nextVblankEnd_ != 0 ? std::min(nextVblankStart_, nextVblankEnd_) : nextVblankStart_;
                if (const auto t = timers_->nextInterrupt(cpu_.retired)) next = std::min(next, *t);
                cpu_.retired = std::max(cpu_.retired, next);
                ++idleSkips_;
                if (idleSkips_ > 100'000) {
                    stopReason = "deadlock";
                    stopDetail = "no thread became ready after 100000 idle periods";
                    break;
                }
                continue;
            }
        }
        if (cpu_.pc == kernel::Kernel::kCallbackReturn) {
            stopReason = "unexpected return";
            stopDetail = "execution reached the kernel callback return address outside a callback";
            break;
        }
        notePc(cpu_);
        if (!hooks_.empty()) {
            hle::HookOutcome ho;
            const std::uint32_t caller = cpu_.r(31).u32(0);
            const hle::Hook* h = nullptr;
            try {
                h = hooks_.run(cpu_, memory_, ho);
            } catch (const std::exception& e) {
                ho = hle::HookOutcome::stop(std::string("guest memory access failed: ") + e.what());
                h = hooks_.find(cpu_.pc);
            }
            if (h != nullptr && ho.action != hle::HookOutcome::Action::Decline) {
                if (ho.action != hle::HookOutcome::Action::Stop) continue;
                stopReason = "native replacement";
                stopDetail = h->name + ": " + ho.detail + " (return address " + where(caller) + ")";
                break;
            }
        }
        ++slices_;
        const std::uint64_t sliceStart = cpu_.retired;
        std::uint64_t sliceLimit = instructionsToNextEvent(cpu_.retired);
        if (!opt_.profile.empty()) sliceLimit = std::min(sliceLimit, kProfileStride);
        const auto r = opt_.referenceInterpreter ? in.step() : fast.run(sliceLimit).result;
        if (!opt_.profile.empty() && cpu_.retired != sliceStart) {
            auto& p = profile_[cpu_.pc];
            p.first += cpu_.retired - sliceStart;
            ++p.second;
        }
        if (r.ok()) continue;
        if (r.reason == interp::StopReason::Exception && r.exception == ee::ExcCode::Sys) {
            const auto k = kernel_->syscall(cpu_, false);
            if (k.action == kernel::Action::Continue || k.action == kernel::Action::Switched) continue;
            if (k.action == kernel::Action::Idle) {
                idle = true;
                continue;
            }
            stopReason = k.action == kernel::Action::Exit ? "exit" : "kernel call";
            stopDetail = k.detail + " at " + where(r.pc);
            break;
        }
        stopReason = r.reason == interp::StopReason::Exception ? "exception" : "interpreter";
        stopDetail = std::string(r.detail) + " (code " + std::to_string(static_cast<int>(r.exception)) + ") at " +
                     where(r.pc) + (r.badVAddr ? ", address " + hex32(r.badVAddr) : "");
        break;
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    fastPath_ += fast.fastPathCount();
    referencePath_ += fast.referenceCount();

    if (mixer_) {
        mixer_->advanceTo(guestSeconds(cpu_.retired));
        log("audio: " + std::to_string(mixer_->framesRendered()) + " frames (" +
            std::to_string(static_cast<double>(mixer_->framesRendered()) / sound::kOutputRate) + " s) mixed, peak " +
            std::to_string(mixer_->peak()) +
            (audioDevice_ ? ", live underruns " + std::to_string(audioDevice_->underruns()) + ", dropped " +
                                std::to_string(audioDevice_->dropped())
                          : std::string()));
    }
    log("stop: " + stopReason + (stopDetail.empty() ? "" : ": " + stopDetail));
    for (const auto& [addr, bytes] : opt_.peeks) {
        for (std::uint32_t off = 0; off < bytes; off += 16) {
            std::string line = "peek " + hex32(addr + off) + ":";
            for (std::uint32_t w = off; w < std::min(bytes, off + 16u); w += 4) {
                try {
                    line += " " + hex32(memory_.load32(addr + w)).substr(2);
                } catch (const std::exception&) {
                    line += " ????????";
                }
            }
            log(line);
        }
    }
    log("retired " + std::to_string(cpu_.retired) + " instructions in " + std::to_string(seconds) + " s, " +
        std::to_string(vblanks_) + " vblanks, " + std::to_string(entered_.size()) + " functions entered, " +
        std::to_string(mmio_.size()) + " distinct MMIO accesses");
    if (!opt_.referenceInterpreter) {
        const auto& cs = codeCache_->stats();
        log("fast interpreter: " + std::to_string(slices_) + " loop passes, " + std::to_string(fastPath_) +
            " instructions on the fast path, " + std::to_string(referencePath_) + " on the reference path, " +
            std::to_string(cs.decodes) + " words decoded, " + std::to_string(cs.invalidations) + " re-decoded");
    }
    if (decomp_) {
        for (const auto& l : decomp_->report()) log("decomp: " + l);
        log("decomp: " + std::to_string(decomp_->totalMismatches()) + " mismatches in all");
    }
    log("last instructions:");
    for (std::size_t i = 0; i < ring_.size(); ++i) {
        const auto pc = ring_[(ringPos_ + i) % ring_.size()];
        if (pc != 0) logFile_ << "  " << where(pc) << '\n';
    }
    log(ee::formatState(cpu_));
    writeReport(stopReason, stopDetail);
    if (!opt_.profile.empty()) writeProfile();
    if (!opt_.callCounts.empty()) writeCallCounts();
    return 0;
}

// --profile: one line per sampled PC: pc, instructions (those of the slices that ended there),
// samples. Instructions run inside native replacements' guest calls and in nested runs (interrupt
// handlers, kernel callbacks) are not counted.
void Harness::writeProfile()
{
    std::vector<std::pair<std::uint32_t, std::pair<std::uint64_t, std::uint64_t>>> rows(profile_.begin(), profile_.end());
    std::sort(rows.begin(), rows.end());
    std::ofstream f(opt_.profile);
    f << "pc,instructions,samples\n";
    for (const auto& [pc, v] : rows) f << hex32(pc) << ',' << v.first << ',' << v.second << '\n';
    log("profile: " + std::to_string(rows.size()) + " sampled PCs written to " + opt_.profile.string());
}

// --call-counts: one line per function start: pc, calls (entries seen by the run loop, including
// nested runs), symbol name; most called first. Counting keeps every function start a fast-
// interpreter stop, so a call ends its slice (a shorter slice than without it) and passes
// notePc, which counts it. Written even for functions the run only entered once.
void Harness::writeCallCounts()
{
    std::vector<std::pair<std::uint32_t, std::uint64_t>> rows(callCounts_.begin(), callCounts_.end());
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
        return a.second != b.second ? a.second > b.second : a.first < b.first;
    });
    std::uint64_t total = 0;
    for (const auto& [pc, n] : rows) total += n;
    std::ofstream f(opt_.callCounts);
    f << "pc,calls,name\n";
    for (const auto& [pc, n] : rows) f << hex32(pc) << ',' << n << ',' << symbols_.describe(pc) << '\n';
    log("call counts: " + std::to_string(rows.size()) + " functions, " + std::to_string(total) +
        " calls written to " + opt_.callCounts.string());
    constexpr std::size_t kTop = 25;
    for (std::size_t i = 0; i < rows.size() && i < kTop; ++i)
        log("calls: " + std::to_string(rows[i].second) + " " + where(rows[i].first));
}

// The GPU's local memory, read back into the core's copy.
const graphics::GsLocalMemory& Harness::gpuReadback()
{
    gpu_->download(gsCore_->memory());
    return gsCore_->memory();
}

// Builds this frame's DualShock 2 state from the pad script and the live input and hands it to
// the IOP pad manager, which writes it into the game's pad area at this vblank.
void Harness::updatePad()
{
    input::Ds2Report r;
    if (input_) {
        const input::HostInputState host = input_->poll();
        r = input::mapToDualShock2(host);
        if (host.key(input::Key::Tab) != fastForward_) {
            fastForward_ = !fastForward_;
            if (++fastForwardChanges_ <= 10000)
                log(std::string("window: fast-forward ") + (fastForward_ ? "on" : "off") + " at vblank " + std::to_string(vblanks_));
        }
    }
    if (padScript_) {
        r.buttons |= padScript_->buttonsAt(vblanks_);
        input::fillPressureFromButtons(r);
    }
    iop::PadInput in;
    in.buttons = r.buttons;
    in.leftX = r.leftX;
    in.leftY = r.leftY;
    in.rightX = r.rightX;
    in.rightY = r.rightY;
    in.pressure = r.pressure;
    pad_->setInput(in);
    if (r.buttons != padButtons_) {
        ++padChanges_;
        char buf[64];
        std::snprintf(buf, sizeof buf, "pad: buttons 0x%04X at vblank %llu", r.buttons,
                      static_cast<unsigned long long>(vblanks_));
        if (padChanges_ <= 10000) log(buf);
        padButtons_ = r.buttons;
    }
}

// Holds a windowed run to the guest's vblank rate so the game plays at its own speed. It never
// runs ahead of real time; when the host falls behind it restarts the schedule instead of
// rushing to catch up.
void Harness::pace()
{
    using clock = std::chrono::steady_clock;
    if (fastForward_) { // pacing starts again from the moment Tab is released
        paceStart_ = clock::now();
        paceVblanks_ = 0;
        return;
    }
    ++paceVblanks_;
    const double seconds = static_cast<double>(paceVblanks_) * static_cast<double>(opt_.cyclesPerVblank) / 294'912'000.0;
    const auto due = *paceStart_ + std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(seconds));
    const auto now = clock::now();
    if (now < due) std::this_thread::sleep_until(due);
    else if (now - due > std::chrono::milliseconds(100)) {
        paceStart_ = now;
        paceVblanks_ = 0;
    }
}

void Harness::presentFrame()
{
    std::uint64_t regs[15];
    for (unsigned r = 0; r < 15; ++r) regs[r] = gs_->display(r);
    // Only the blocks the two read circuits show come back from the GPU (the rest of the core's
    // copy is stale until the next full readback, which every other reader does).
    for (const auto& range : graphics::displayBlocks(regs))
        if (range.count != 0) gpu_->downloadBlocks(gsCore_->memory(), range.first, range.count);
    const auto frame = graphics::composeDisplay(gsCore_->memory(), regs);
    if (!presenter_->present(frame.width, frame.height, frame.rgba)) windowClosed_ = true;
}

void Harness::dumpGs()
{
    const auto dir = opt_.out / ("gs-" + std::to_string(cpu_.retired));
    std::filesystem::create_directories(dir);
    gpuReadback();
    const auto& words = gsCore_->memory().words();
    std::ofstream(dir / "gsmem.bin", std::ios::binary)
        .write(reinterpret_cast<const char*>(words.data()), static_cast<std::streamsize>(words.size() * 4u));
    auto save = [&](const std::string& file, const graphics::RgbaImage& img) {
        const auto bmp = graphics::encodeBmp(img);
        std::ofstream(dir / file, std::ios::binary)
            .write(reinterpret_cast<const char*>(bmp.data()), static_cast<std::streamsize>(bmp.size()));
    };
    std::string list;
    for (const auto& [key, t] : gsCore_->uploadTargets()) {
        const std::uint32_t w = t.x1 - t.x0, h = t.y1 - t.y0;
        if (graphics::transferBits(t.psm) < 16 || w < 16 || h < 16 || w > 2048 || h > 2048) continue;
        char name[96];
        std::snprintf(name, sizeof name, "upload_bp%04X_bw%u_%s_%ux%u.bmp", t.bp, t.bw, graphics::psmName(t.psm), w, h);
        save(name, graphics::readRgba(gsCore_->memory(), t.psm, t.bp, t.bw, t.x0, t.y0, w, h));
        list += std::string(" ") + name;
    }
    // Displayed read circuits (PMODE EN1/EN2; DISPFBn, DISPLAYn), unscaled, without merging.
    const std::uint64_t pmode = gs_->display(0);
    for (unsigned c = 0; c < 2; ++c) {
        if (((pmode >> c) & 1u) == 0) continue;
        const std::uint64_t fb = gs_->display(7 + c * 2), disp = gs_->display(8 + c * 2);
        const auto psm = graphics::psmFromField(static_cast<std::uint32_t>((fb >> 15) & 0x1F));
        const auto magh = static_cast<std::uint32_t>((disp >> 23) & 0xF) + 1u;
        const auto w = (static_cast<std::uint32_t>((disp >> 32) & 0xFFF) + 1u) / magh;
        const auto h = static_cast<std::uint32_t>((disp >> 44) & 0x7FF) + 1u;
        if (!psm || w == 0 || w > 2048 || h > 2048) continue;
        const std::string name = "display" + std::to_string(c + 1) + ".bmp";
        save(name, graphics::readRgba(gsCore_->memory(), *psm, static_cast<std::uint32_t>(fb & 0x1FF) * 32u,
                                      static_cast<std::uint32_t>((fb >> 9) & 0x3F),
                                      static_cast<std::uint32_t>((fb >> 32) & 0x7FF),
                                      static_cast<std::uint32_t>((fb >> 43) & 0x7FF), w, h));
        list += " " + name;
    }
    // The merged picture of both read circuits (PCRTC), as shown on screen.
    {
        std::uint64_t regs[15];
        for (unsigned r = 0; r < 15; ++r) regs[r] = gs_->display(r);
        const auto frame = graphics::composeDisplay(gsCore_->memory(), regs);
        if (frame.width != 0) {
            save("frame.bmp", frame);
            list += " frame.bmp";
        }
    }
    // Draw groups (FRAME / TEX0 per primitive) and the display registers, as text.
    {
        std::ofstream t(dir / "draws.txt", std::ios::binary);
        char line[256];
        for (unsigned r = 0; r < 15; ++r) {
            std::snprintf(line, sizeof line, "display reg %u = 0x%016llX\n", r,
                          static_cast<unsigned long long>(gs_->display(r)));
            t << line;
        }
        for (const auto& [key, g] : gsCore_->drawGroups()) {
            std::snprintf(line, sizeof line,
                          "prim %u tme %d abe %d fbp 0x%04X fbw %u fpsm 0x%02X tbp 0x%04X tbw %u tpsm 0x%02X: %llu prims\n",
                          static_cast<unsigned>(g.type), g.textured ? 1 : 0, g.blended ? 1 : 0, g.fbp, g.fbw, g.fpsm,
                          g.tbp, g.tbw, g.tpsm, static_cast<unsigned long long>(g.primitives));
            t << line;
        }
    }
    log("gs dump at " + std::to_string(cpu_.retired) + ": " + dir.string() + ":" + list + " draws.txt");
}

void Harness::writeReport(const std::string& stopReason, const std::string& stopDetail)
{
    std::ofstream o(opt_.out / "boot-run.json", std::ios::binary | std::ios::trunc);
    json::JsonWriter w(o);
    w.beginObject();
    w.key("schema").value("p3fes.boot-run/1");
    w.key("elf").value(opt_.elf.filename().string());
    w.key("entry").value(hex32(entry_));
    w.key("stop").beginObject();
    w.key("reason").value(stopReason);
    w.key("detail").value(stopDetail);
    w.key("pc").value(hex32(cpu_.pc));
    w.key("function").value(symbols_.describe(cpu_.pc));
    w.endObject();
    w.key("retired_instructions").value(cpu_.retired);
    w.key("cycles_per_vblank").value(opt_.cyclesPerVblank);
    w.key("vblanks").value(vblanks_);
    if (mixer_) {
        w.key("audio").beginObject();
        w.key("frames_mixed").value(mixer_->framesRendered());
        w.key("peak").value(static_cast<std::int64_t>(mixer_->peak()));
        w.key("wav").value(opt_.audioOut.string());
        w.endObject();
    }
    w.key("current_thread").value(static_cast<std::int64_t>(kernel_->currentThread()));
    w.key("syscalls").beginArray();
    for (const auto& [n, c] : kernel_->syscallCounts()) {
        w.beginObject();
        w.key("number").value(static_cast<std::int64_t>(n));
        const auto name = kernel::syscallName(n);
        w.key("name").value(name ? *name : std::string_view("?"));
        w.key("count").value(c);
        w.endObject();
    }
    w.endArray();
    w.key("threads").beginArray();
    for (const auto& [id, t] : kernel_->threads()) {
        w.beginObject();
        w.key("id").value(static_cast<std::int64_t>(id));
        w.key("entry").value(hex32(t.entry));
        w.key("function").value(symbols_.describe(t.entry));
        w.key("priority").value(t.priority);
        w.key("status").value(static_cast<std::uint32_t>(t.status));
        w.key("pc").value(hex32(id == kernel_->currentThread() ? cpu_.pc : t.context.pc));
        w.endObject();
    }
    w.endArray();
    w.key("iop_modules").beginArray();
    for (const auto& m : loadfile_->modules()) {
        w.beginObject();
        w.key("id").value(m.id);
        w.key("source").value(m.source);
        w.key("found").value(m.found);
        w.endObject();
    }
    w.endArray();
    w.key("rpc_servers").beginArray();
    for (const auto& [sid, st] : sif_->stats()) {
        w.beginObject();
        w.key("server").value(hex32(sid));
        w.key("binds").value(st.binds);
        w.key("calls").beginObject();
        for (const auto& [fn, n] : st.calls) w.key(std::to_string(fn)).value(n);
        w.endObject();
        w.endObject();
    }
    w.endArray();
    w.key("mmio").beginArray();
    for (const auto& [k, st] : mmio_) {
        w.beginObject();
        w.key("address").value(hex32(k.paddr));
        w.key("size").value(static_cast<std::uint32_t>(k.size));
        w.key("access").value(k.write ? "write" : "read");
        w.key("count").value(st.count);
        w.key("first_pc").value(hex32(st.firstPc));
        w.key("first_function").value(symbols_.describe(st.firstPc));
        w.key("last_value").value(hex32(static_cast<std::uint32_t>(st.lastValue)));
        w.endObject();
    }
    w.endArray();
    w.key("native_replacements_called").beginArray();
    for (const auto& [a, h] : hooks_.all()) {
        if (h.calls == 0) continue;
        w.beginObject();
        w.key("address").value(hex32(a));
        w.key("name").value(h.name);
        w.key("calls").value(h.calls);
        w.endObject();
    }
    w.endArray();
    if (libsdr_) {
        w.key("libsdr_commands").beginArray();
        for (const auto& [cmd, n] : libsdr_->commandCounts()) {
            w.beginObject();
            w.key("command").value(hex32(cmd));
            w.key("calls").value(n);
            w.endObject();
        }
        w.endArray();
        // SPU2 sound memory as the voice transfers left it (no playback reads it yet).
        const auto spu = libsdr_->libsd().soundMemory();
        std::uint64_t nonzero = 0;
        for (const auto b : spu) nonzero += b != 0;
        w.key("sound_memory").beginObject();
        w.key("bytes_transferred").value(libsdr_->libsd().bytesTransferred());
        w.key("nonzero_bytes").value(nonzero);
        w.endObject();
    }
    // Graphics path: what reached the GIF/GS and what was not carried out.
    w.key("input").beginObject();
    w.key("live").value(input_ ? std::string(input_->describe()) : std::string("none"));
    w.key("pad_script").value(opt_.padScript.string());
    w.key("button_changes").value(padChanges_);
    w.key("fast_forward_changes").value(fastForwardChanges_);
    w.endObject();
    w.key("graphics").beginObject();
    w.key("dma_channels").beginArray();
    for (const auto& c : dmaChannels_) {
        w.beginObject();
        w.key("channel").value(c->name());
        w.key("transfers").value(c->transfers());
        w.key("quadwords").value(c->quadwords());
        if (c->unsupported()) w.key("unsupported").value(*c->unsupported());
        w.endObject();
    }
    w.endArray();
    for (unsigned p = 1; p <= 3; ++p) w.key("gif_path" + std::to_string(p) + "_tags").value(gif_->path(p).tagsRead());
    w.key("gs_primitives_assembled").value(gsCore_->primitivesAssembled());
    if (gsCore_->unsupported()) w.key("gs_unsupported").value(*gsCore_->unsupported());
    if (gif_->unsupported()) w.key("gif_unsupported").value(*gif_->unsupported());
    w.key("vif1_skipped").beginObject();
    for (const auto& [what, n] : vif1_->skipped()) w.key(what).value(n);
    w.endObject();
    w.key("vif1_unpacks").value(vif1_->unpacks());
    w.key("vu1_programs").value(vif1_->vu1().programsRun());
    w.key("vu1_instruction_pairs").value(vif1_->vu1().pairsExecuted());
    w.key("vu1_xgkicks").value(vif1_->kicks());
    if (presenter_) w.key("window_frames").value(presenter_->framesPresented());
    if (gpu_) {
        w.key("gpu_renderer").beginObject();
        w.key("adapter").value(gpuAdapter_);
        w.key("draw_calls").value(gpu_->drawCalls());
        w.endObject();
    }
    if (vif1_->vu1().unsupported()) w.key("vu1_unsupported").value(*vif1_->vu1().unsupported());
    w.endObject();
    w.key("functions_entered_in_order").beginArray();
    for (const auto& [pc, at] : firstEntries_) {
        w.beginObject();
        w.key("address").value(hex32(pc));
        w.key("name").value(symbols_.describe(pc));
        w.key("at_instruction").value(at);
        w.endObject();
    }
    w.endArray();
    w.endObject();
    w.finish();
}

} // namespace

int main(int argc, char** argv)
{
    Options o;
    try {
        if (argc < 2) throw std::invalid_argument("missing <elf>");
        o.elf = argv[1];
        for (int i = 2; i < argc; ++i) {
            const std::string a = argv[i];
            auto next = [&]() -> std::string {
                if (i + 1 >= argc) throw std::invalid_argument("missing value for " + a);
                return argv[++i];
            };
            if (a == "--symbols") o.symbols = next();
            else if (a == "--max") o.maxInstructions = std::stoull(next());
            else if (a == "--out") o.out = next();
            else if (a == "--cycles-per-vblank") o.cyclesPerVblank = std::stoull(next());
            else if (a == "--argv0") o.argv0 = next();
            else if (a == "--disc") o.disc = next();
            else if (a == "--bindings") o.bindings = next();
            else if (a == "--memcard") o.memcard = next();
            else if (a == "--audio-out") o.audioOut = next();
            else if (a == "--audio-live") o.audioLive = true;
            else if (a == "--window") o.window = true;
            else if (a == "--no-pace") o.noPace = true;
            else if (a == "--pad-script") o.padScript = next();
            else if (a == "--reference-interpreter") o.referenceInterpreter = true;
            else if (a == "--quiet") o.quiet = true;
            else if (a == "--profile") o.profile = next();
            else if (a == "--call-counts") o.callCounts = next();
            else if (a == "--decomp") {
                const std::string m = next();
                if (m == "native") o.decomp = hle::NativeMode::Native;
                else if (m == "verify") o.decomp = hle::NativeMode::Verify;
                else if (m == "off") o.decomp = hle::NativeMode::Off;
                else throw std::invalid_argument("--decomp wants native, verify or off");
            }
            else if (a == "--decomp-verify-first") o.decompVerify.firstCalls = std::stoull(next());
            else if (a == "--decomp-verify-every") o.decompVerify.every = std::stoull(next());
            else if (a == "--decomp-stop-on-mismatch") o.decompVerify.stopOnMismatch = true;
            else if (a == "--gs-dump") {
                o.gsDumps.push_back(std::stoull(next()));
                std::sort(o.gsDumps.begin(), o.gsDumps.end());
            }
            else if (a == "--peek") {
                const std::string v = next();
                const auto colon = v.find(':');
                if (colon == std::string::npos) throw std::invalid_argument("--peek wants <addr>:<bytes>");
                o.peeks.emplace_back(static_cast<std::uint32_t>(std::stoul(v.substr(0, colon), nullptr, 0)),
                                     static_cast<std::uint32_t>(std::stoul(v.substr(colon + 1), nullptr, 0)));
            }
            else throw std::invalid_argument("unknown option " + a);
        }
        Harness h(o);
        return h.run();
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\nusage: p3fes-run <elf> [--symbols <file>] [--max <n>] [--out <dir>] "
                     "[--cycles-per-vblank <n>] [--argv0 <path>] [--disc <dir>] [--bindings sles55354] [--memcard <dir>] [--peek <addr>:<bytes>] [--gs-dump <instructions>] [--audio-out <wav>] [--audio-live] [--window] [--no-pace] [--pad-script <file>] [--reference-interpreter] [--quiet] [--decomp native|verify] [--decomp-verify-first <n>] [--decomp-verify-every <n>] [--decomp-stop-on-mismatch] [--profile <csv>] [--call-counts <csv>]\n";
        return 1;
    }
}
