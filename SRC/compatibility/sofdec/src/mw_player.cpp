#include "p3fes/sofdec/mw_player.hpp"

#include "p3fes/video/program_stream.hpp"
#include "p3fes/sound/adx.hpp"

#include <cmath>
#include <cstdio>

namespace p3fes::sofdec {

using hle::HookOutcome;

namespace {

std::string hex(std::uint32_t v)
{
    char b[16];
    std::snprintf(b, sizeof b, "0x%08X", v);
    return b;
}

std::string readCString(runtime::GuestMemory& m, std::uint32_t addr, std::size_t max = 256)
{
    std::string s;
    for (std::size_t i = 0; i < max; ++i) {
        const auto c = static_cast<char>(m.load8(addr + static_cast<std::uint32_t>(i)));
        if (c == 0) break;
        s.push_back(c);
    }
    return s;
}

constexpr std::size_t kFeedChunk = 0x4000;

} // namespace

struct MwPlayer::Movie {
    std::uint32_t work = 0, workSize = 0;
    std::uint32_t maxWidth = 0, maxHeight = 0;
    std::uint32_t frameSync = 0;
    bool loop = false;
    PlayStatus status = PlayStatus::Stop;
    std::string name;

    std::vector<std::uint8_t> file;
    std::unique_ptr<video::ProgramStream> demux;
    std::unique_ptr<video::MpegVideoDecoder> decoder;
    bool finished = false;
    std::optional<video::Picture> pending;

    double start = 0;
    double fps = 30000.0 / 1001.0;
    std::uint64_t next = 0;  // display index of `pending` / the next picture
    std::uint64_t shown = 0; // frames handed to the game
    bool held = false;
    std::vector<std::uint8_t> pixels;

    // Sound: its own pass over the file, so it can run ahead of the pictures.
    std::unique_ptr<video::ProgramStream> audioDemux;
    std::unique_ptr<sound::AdxDecoder> adx;
    std::shared_ptr<sound::PcmStream> audio;
    bool audioDone = false;
    std::string audioError;

    void stopAudio()
    {
        if (audio) {
            audio->clear();
            audio->close();
            audio.reset();
        }
    }

    void restart(double now)
    {
        // A loop restarts the sound with the pictures; what is queued plays out first.
        if (audio) audio->close();
        audio.reset();
        audioDemux = std::make_unique<video::ProgramStream>(file);
        adx = std::make_unique<sound::AdxDecoder>();
        audioDone = false;
        demux = std::make_unique<video::ProgramStream>(file);
        decoder = std::make_unique<video::MpegVideoDecoder>();
        finished = false;
        pending.reset();
        start = now;
        next = 0;
        held = false;
        status = PlayStatus::Playing;
    }

    // The next picture in display order into `pending`; false at the end of the stream.
    bool pull()
    {
        if (pending) return true;
        while (decoder->picturesReady() == 0) {
            if (!decoder->error().empty()) return false;
            if (finished) return false;
            std::size_t fed = 0;
            while (fed < kFeedChunk) {
                auto pkt = demux->next();
                if (!pkt) {
                    decoder->finish();
                    finished = true;
                    break;
                }
                if (pkt->streamId != 0xE0) continue; // the ADX audio (0xC0) is not played
                decoder->feed(pkt->payload);
                fed += pkt->payload.size();
            }
        }
        pending = decoder->takePicture();
        if (const auto& seq = decoder->sequence(); seq && seq->fpsNumerator > 0)
            fps = static_cast<double>(seq->fpsNumerator) / seq->fpsDenominator;
        return pending.has_value();
    }

    // Decodes sound until it reaches `ahead` seconds past the movie's start.
    template <typename Open>
    void pumpAudio(double ahead, Open&& open)
    {
        while (!audioDone) {
            if (const auto& h = adx->header(); h && static_cast<double>(adx->framesDecoded()) / h->sampleRate >= ahead) return;
            auto pkt = audioDemux->next();
            if (!pkt) {
                audioDone = true;
                break;
            }
            if (pkt->streamId != 0xC0) continue;
            adx->feed(pkt->payload);
            if (!adx->error().empty()) {
                audioError = adx->error();
                audioDone = true;
                break;
            }
            if (!audio && adx->header()) audio = open(adx->header()->channels, adx->header()->sampleRate);
            auto pcm = adx->take();
            if (audio) audio->push(pcm);
            if (adx->ended()) audioDone = true;
        }
        if (audioDone && audio) audio->close();
    }

    [[nodiscard]] std::string failure() const
    {
        if (!demux->error().empty()) return demux->error();
        return decoder->error();
    }
};

MwPlayer::MwPlayer(MwPlayerConfig config) : config_(std::move(config)) {}
MwPlayer::~MwPlayer() = default;

void MwPlayer::log(const std::string& line) const
{
    if (config_.log) config_.log("sofdec: " + line);
}

hle::HookHandler MwPlayer::notReplaced(std::string what)
{
    return [what = std::move(what)](ee::EEState&, runtime::GuestMemory&) {
        return HookOutcome::stop("Sofdec entry point not replaced: " + what);
    };
}

std::uint32_t MwPlayer::workSize(std::uint32_t width, std::uint32_t height)
{
    const std::uint32_t w = (width + 15) & ~15u, h = (height + 15) & ~15u;
    return w * h * 4 + 0x40; // one RGBA32 frame, and room to align it to 64 bytes
}

void MwPlayer::toColumns(const video::Picture& p, std::uint8_t alpha, std::vector<std::uint8_t>& out)
{
    const int w = p.displayWidth & ~15, h = p.displayHeight & ~15;
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(p.displayWidth) * static_cast<std::size_t>(p.displayHeight) * 4);
    video::MpegVideoDecoder::toRgba(p, rgba, alpha);
    out.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
    std::uint8_t* o = out.data();
    for (int col = 0; col < w; col += 16)
        for (int y = 0; y < h; ++y) {
            const std::uint8_t* src = &rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(p.displayWidth) + static_cast<std::size_t>(col)) * 4];
            std::copy(src, src + 64, o);
            o += 64;
        }
}

void MwPlayer::pumpAudio(Movie& mv, double now)
{
    if (!config_.openAudio || !mv.audioDemux) return;
    constexpr double kAhead = 1.0; // seconds of sound queued past guest time
    const std::string name = mv.name;
    mv.pumpAudio(now - mv.start + kAhead, [this, &name](unsigned channels, std::uint32_t rate) {
        return config_.openAudio("movie " + name, channels, rate);
    });
    if (!mv.audioError.empty()) {
        log("'" + mv.name + "' audio: " + mv.audioError);
        mv.audioError.clear();
    }
}

MwPlayer::Movie* MwPlayer::find(std::uint32_t handle)
{
    auto it = movies_.find(handle);
    return it == movies_.end() ? nullptr : it->second.get();
}

const MwPlayer::Movie* MwPlayer::movie(std::uint32_t handle) const
{
    auto it = movies_.find(handle);
    return it == movies_.end() ? nullptr : it->second.get();
}

PlayStatus MwPlayer::status(std::uint32_t handle) const
{
    const Movie* mv = movie(handle);
    return mv ? mv->status : PlayStatus::Error;
}

std::uint64_t MwPlayer::framesShown(std::uint32_t handle) const
{
    const Movie* mv = movie(handle);
    return mv ? mv->shown : 0;
}

HookOutcome MwPlayer::calcWorkCprmSfd(ee::EEState& s, runtime::GuestMemory& m)
{
    const std::uint32_t cprm = hle::argument(s, 0);
    if (cprm == 0) {
        log("mwPlyCalcWorkCprmSfd: cprm is NULL");
        hle::setResult(s, 0);
        return HookOutcome::returned();
    }
    // Decision: the native player needs only one output frame of guest memory; the library's own
    // size (read buffers, IPU work, reference pictures) is not reproduced.
    hle::setResult(s, workSize(m.load32(cprm + CreateParams::kMaxWidth), m.load32(cprm + CreateParams::kMaxHeight)));
    return HookOutcome::returned();
}

HookOutcome MwPlayer::createSofdec(ee::EEState& s, runtime::GuestMemory& m)
{
    const std::uint32_t cprm = hle::argument(s, 0);
    std::uint32_t handle = 0;
    if (cprm == 0) {
        log("mwPlyCreateSofdec: cprm is NULL");
    } else {
        auto mv = std::make_unique<Movie>();
        mv->maxWidth = m.load32(cprm + CreateParams::kMaxWidth);
        mv->maxHeight = m.load32(cprm + CreateParams::kMaxHeight);
        mv->work = m.load32(cprm + CreateParams::kWork);
        mv->workSize = m.load32(cprm + CreateParams::kWorkSize);
        if (mv->work == 0 || mv->workSize < workSize(mv->maxWidth, mv->maxHeight)) {
            log("mwPlyCreateSofdec: work buffer " + hex(mv->work) + " size " + hex(mv->workSize) + " too small");
        } else {
            // Decision: the handle is the work buffer's address (guest memory the game owns for as
            // long as the player lives, and never NULL).
            handle = mv->work;
            log("create " + hex(handle) + " for " + std::to_string(mv->maxWidth) + "x" + std::to_string(mv->maxHeight));
            movies_[handle] = std::move(mv);
        }
    }
    hle::setResult(s, handle);
    return HookOutcome::returned();
}

HookOutcome MwPlayer::destroy(ee::EEState& s, runtime::GuestMemory&)
{
    const std::uint32_t h = hle::argument(s, 0);
    if (Movie* mv = find(h)) mv->stopAudio();
    if (movies_.erase(h) != 0) log("destroy " + hex(h));
    hle::setResult(s, 0);
    return HookOutcome::returned();
}

HookOutcome MwPlayer::setFrmSync(ee::EEState& s, runtime::GuestMemory&)
{
    if (Movie* mv = find(hle::argument(s, 0))) mv->frameSync = hle::argument(s, 1);
    else log("mwPlySetFrmSync: handle is invalid");
    hle::setResult(s, 0);
    return HookOutcome::returned();
}

HookOutcome MwPlayer::start(ee::EEState& s, runtime::GuestMemory& m, bool loop)
{
    const std::uint32_t h = hle::argument(s, 0), fname = hle::argument(s, 1);
    hle::setResult(s, 0);
    Movie* mv = find(h);
    if (!mv) {
        log("mwPlyStartFname: handle is invalid");
        return HookOutcome::returned();
    }
    if (fname == 0) {
        log("mwPlyStartFname: fname is NULL");
        mv->status = PlayStatus::Error;
        return HookOutcome::returned();
    }
    mv->name = readCString(m, fname);
    mv->loop = loop;
    auto data = config_.openFile ? config_.openFile(mv->name) : std::nullopt;
    if (!data) {
        log("start '" + mv->name + "': file not found");
        mv->status = PlayStatus::Error;
        return HookOutcome::returned();
    }
    mv->file = std::move(*data);
    mv->restart(config_.guestSeconds ? config_.guestSeconds() : 0.0);
    mv->shown = 0;
    log("start '" + mv->name + "' (" + std::to_string(mv->file.size()) + " bytes" + (loop ? ", looping" : "") +
        (config_.openAudio ? ")" : "; no audio output)"));
    pumpAudio(*mv, config_.guestSeconds ? config_.guestSeconds() : 0.0);
    return HookOutcome::returned();
}

HookOutcome MwPlayer::startFname(ee::EEState& s, runtime::GuestMemory& m) { return start(s, m, false); }
HookOutcome MwPlayer::startFnameLp(ee::EEState& s, runtime::GuestMemory& m) { return start(s, m, true); }

HookOutcome MwPlayer::releaseLp(ee::EEState& s, runtime::GuestMemory&)
{
    if (Movie* mv = find(hle::argument(s, 0))) mv->loop = false;
    else log("mwPlyReleaseLp: handle is invalid");
    hle::setResult(s, 0);
    return HookOutcome::returned();
}

HookOutcome MwPlayer::getCurFrm(ee::EEState& s, runtime::GuestMemory& m)
{
    const std::uint32_t h = hle::argument(s, 0), frm = hle::argument(s, 1);
    hle::setResult(s, 0);
    if (frm != 0) m.fill(frm, FrameObject::kSize, 0);
    Movie* mv = find(h);
    if (!mv) {
        log("mwPlyGetCurFrm: handle is invalid");
        return HookOutcome::returned();
    }
    if (frm == 0 || mv->status != PlayStatus::Playing || mv->held) return HookOutcome::returned();

    const double now = config_.guestSeconds ? config_.guestSeconds() : 0.0;
    pumpAudio(*mv, now);
    const auto due = static_cast<std::uint64_t>(std::floor(std::max(0.0, now - mv->start) * mv->fps));
    if (mv->next > due) return HookOutcome::returned(); // not yet time for the next frame

    // Late: pictures whose time has passed are dropped (decoded, not shown).
    for (;;) {
        if (!mv->pull()) {
            if (!mv->failure().empty()) {
                log("'" + mv->name + "': " + mv->failure());
                mv->status = PlayStatus::Error;
                return HookOutcome::returned();
            }
            if (mv->loop) {
                mv->restart(now);
                if (!mv->pull()) {
                    mv->status = PlayStatus::Error;
                    return HookOutcome::returned();
                }
                break;
            }
            log("'" + mv->name + "' ended after " + std::to_string(mv->shown) + " frames");
            mv->status = PlayStatus::PlayEnd;
            return HookOutcome::returned();
        }
        if (mv->next >= due) break;
        mv->pending.reset();
        ++mv->next;
    }

    const video::Picture& p = *mv->pending;
    const std::uint32_t w = static_cast<std::uint32_t>(p.displayWidth), hgt = static_cast<std::uint32_t>(p.displayHeight);
    if (w > mv->maxWidth || hgt > mv->maxHeight || (w & 15) != 0 || (hgt & 15) != 0) {
        // The game's upload works in whole 16x16 blocks of its own buffer size.
        log("'" + mv->name + "': picture " + std::to_string(w) + "x" + std::to_string(hgt) +
            " does not fit the player's " + std::to_string(mv->maxWidth) + "x" + std::to_string(mv->maxHeight));
        mv->status = PlayStatus::Error;
        return HookOutcome::returned();
    }
    toColumns(p, config_.alpha, mv->pixels);
    const std::uint32_t buffer = (mv->work + 0x3F) & ~0x3Fu;
    m.writeBytes(buffer, mv->pixels);
    m.store32(frm + FrameObject::kBuffer, buffer);
    m.store32(frm + FrameObject::kWidth, w);
    m.store32(frm + FrameObject::kHeight, hgt);
    m.store32(frm + FrameObject::kWidthBlocks, w / 16);
    m.store32(frm + FrameObject::kHeightBlocks, hgt / 16);
    m.store32(frm + FrameObject::kFrameNumber, static_cast<std::uint32_t>(mv->next));
    mv->pending.reset();
    ++mv->next;
    ++mv->shown;
    mv->held = true;
    return HookOutcome::returned();
}

HookOutcome MwPlayer::relCurFrm(ee::EEState& s, runtime::GuestMemory&)
{
    if (Movie* mv = find(hle::argument(s, 0))) mv->held = false;
    else log("mwPlyRelCurFrm: handle is invalid");
    hle::setResult(s, 0);
    return HookOutcome::returned();
}

HookOutcome MwPlayer::getStat(ee::EEState& s, runtime::GuestMemory&)
{
    const Movie* mv = find(hle::argument(s, 0));
    if (!mv) log("mwPlyGetStat: handle is invalid");
    hle::setResult(s, static_cast<std::uint32_t>(mv ? mv->status : PlayStatus::Error));
    return HookOutcome::returned();
}

} // namespace p3fes::sofdec
