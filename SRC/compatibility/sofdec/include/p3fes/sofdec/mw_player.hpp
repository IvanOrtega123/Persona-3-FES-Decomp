// Native replacement of CRI Sofdec's movie player API (mwPly, "CRI MWSFD/PS2EE") at the calls a
// game makes (docs/video-playback.md). The movie is demultiplexed and decoded on the host
// (engine/video) instead of by the library's IPU driver; finished frames are written to the
// work buffer the game gave the player, in the layout the game's upload code reads.
//
// What the structures hold is learnt from how the game fills and reads them (Observed, SLES-55354
// H_SfdPlay task), not from CRI documentation; each field is marked in the doc. No game addresses
// here: the bindings live in game/.
//
// Audio: the SFD's ADX track (stream 0xC0) is decoded natively and pushed to the host mixer
// (engine/audio) as one PCM stream per movie, kept about a second ahead of guest time. Pictures
// and sound are both timed from the movie's start in guest time.
#pragma once

#include "p3fes/ee/ee_state.hpp"
#include "p3fes/hle/function_hooks.hpp"
#include "p3fes/runtime/guest_memory.hpp"
#include "p3fes/video/mpeg_video.hpp"
#include "p3fes/sound/mixer.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace p3fes::sofdec {

// mwPlyGetStat values the game tests (Observed: 3 and 4 end the movie). Names follow the meaning
// the game gives them; the numbers 0-2 are Hypothesis (stopped, preparing, playing).
enum class PlayStatus : std::uint32_t { Stop = 0, Prepare = 1, Playing = 2, PlayEnd = 3, Error = 4 };

// Creation parameters (cprm), as the game fills them before mwPlyCalcWorkCprmSfd.
struct CreateParams {
    static constexpr std::uint32_t kMaxWidth = 0x08;  // Observed: movie width from the game's table
    static constexpr std::uint32_t kMaxHeight = 0x0C; // Observed: movie height
    static constexpr std::uint32_t kWork = 0x18;      // Observed: work buffer the game allocated
    static constexpr std::uint32_t kWorkSize = 0x1C;  // Observed: the CalcWork result, stored back
};

// Frame object written by mwPlyGetCurFrm (0x90 bytes, Observed size: the game copies 0x90).
struct FrameObject {
    static constexpr std::uint32_t kSize = 0x90;
    static constexpr std::uint32_t kBuffer = 0x00;      // Observed: NULL means no frame
    static constexpr std::uint32_t kWidth = 0x0C;       // Observed: memcpy of width*height*4
    static constexpr std::uint32_t kHeight = 0x10;
    static constexpr std::uint32_t kWidthBlocks = 0x14;  // Observed: the upload multiplies by 16
    static constexpr std::uint32_t kHeightBlocks = 0x18;
    static constexpr std::uint32_t kFrameNumber = 0x24;  // Observed: compared with the frame a fade starts
};

struct MwPlayerConfig {
    // Movie file contents for the name the game passes to mwPlyStartFname, or nothing.
    std::function<std::optional<std::vector<std::uint8_t>>(const std::string& guestName)> openFile;
    // Guest time in seconds (frames are shown at the stream's rate against it).
    std::function<double()> guestSeconds;
    std::function<void(const std::string&)> log;
    // Where movie sound goes: a new PCM stream for (name, channels, rate). Unset: movies are silent.
    std::function<std::shared_ptr<sound::PcmStream>(const std::string& name, unsigned channels, std::uint32_t rate)>
        openAudio;
    // Alpha of every pixel (Hypothesis: 0x80, the PS2's 1.0, as the IPU's colour conversion gives
    // with its thresholds at zero).
    std::uint8_t alpha = 0x80;
};

class MwPlayer {
public:
    explicit MwPlayer(MwPlayerConfig config);
    ~MwPlayer();

    // Guest entry points: arguments in $a0.., result in $v0.
    hle::HookOutcome calcWorkCprmSfd(ee::EEState& s, runtime::GuestMemory& m); // (cprm) -> work size
    hle::HookOutcome createSofdec(ee::EEState& s, runtime::GuestMemory& m);    // (cprm) -> handle
    hle::HookOutcome destroy(ee::EEState& s, runtime::GuestMemory& m);         // (handle)
    hle::HookOutcome setFrmSync(ee::EEState& s, runtime::GuestMemory& m);      // (handle, mode)
    hle::HookOutcome startFname(ee::EEState& s, runtime::GuestMemory& m);      // (handle, fname)
    hle::HookOutcome startFnameLp(ee::EEState& s, runtime::GuestMemory& m);    // (handle, fname), loops
    hle::HookOutcome releaseLp(ee::EEState& s, runtime::GuestMemory& m);       // (handle): stop looping
    hle::HookOutcome getCurFrm(ee::EEState& s, runtime::GuestMemory& m);       // (handle, frame object)
    hle::HookOutcome relCurFrm(ee::EEState& s, runtime::GuestMemory& m);       // (handle)
    hle::HookOutcome getStat(ee::EEState& s, runtime::GuestMemory& m);         // (handle) -> status

    static hle::HookHandler notReplaced(std::string what);

    // Work buffer the player needs for a movie of at most width x height: one RGBA32 frame.
    static std::uint32_t workSize(std::uint32_t width, std::uint32_t height);

    // Writes a picture in the frame layout the game uploads (Observed, func_00193620 in
    // SLES-55354): 16-pixel-wide columns, each column all rows top to bottom, 64 bytes per row.
    static void toColumns(const video::Picture& p, std::uint8_t alpha, std::vector<std::uint8_t>& out);

    struct Movie;
    [[nodiscard]] const Movie* movie(std::uint32_t handle) const;
    [[nodiscard]] PlayStatus status(std::uint32_t handle) const;
    [[nodiscard]] std::uint64_t framesShown(std::uint32_t handle) const;

private:
    hle::HookOutcome start(ee::EEState& s, runtime::GuestMemory& m, bool loop);
    Movie* find(std::uint32_t handle);
    void pumpAudio(Movie& mv, double now);
    void log(const std::string& line) const;

    MwPlayerConfig config_;
    std::map<std::uint32_t, std::unique_ptr<Movie>> movies_;
};

} // namespace p3fes::sofdec
