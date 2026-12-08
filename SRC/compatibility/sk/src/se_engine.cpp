#include "p3fes/sk/se_engine.hpp"

#include <cstdio>
#include <cstring>

namespace p3fes::sk {

namespace {

constexpr std::uint32_t kNone = 0xFFFFFFFFu;

// 0x0BB0 divides by 127 * 127 with a multiply-high by 0x040C2051.
std::uint32_t div16129(std::uint32_t v) { return v / 16129u; }

std::string hex(const char* what, std::uint32_t v)
{
    char b[96];
    std::snprintf(b, sizeof b, "%s 0x%X", what, v);
    return b;
}

} // namespace

SeEngine::SeEngine(unsigned players, std::span<const std::uint8_t> iopRam, Log log)
    : iop_(iopRam), log_(std::move(log)), instances_(players)
{
}

bool SeEngine::readByte(std::uint32_t addr, std::uint8_t& out) const
{
    if (addr >= iop_.size()) return false;
    out = iop_[addr];
    return true;
}

bool SeEngine::readHalf(std::uint32_t addr, std::uint16_t& out) const
{
    if (addr >= iop_.size() || iop_.size() - addr < 2) return false;
    out = static_cast<std::uint16_t>(iop_[addr] | (iop_[addr + 1] << 8));
    return true;
}

bool SeEngine::readWord(std::uint32_t addr, std::uint32_t& out) const
{
    if (addr >= iop_.size() || iop_.size() - addr < 4) return false;
    out = static_cast<std::uint32_t>(iop_[addr]) | (static_cast<std::uint32_t>(iop_[addr + 1]) << 8) |
          (static_cast<std::uint32_t>(iop_[addr + 2]) << 16) | (static_cast<std::uint32_t>(iop_[addr + 3]) << 24);
    return true;
}

// 0x0330: a chunk starts with "SCEI" and its name, each word stored byte-reversed ("IECS").
bool SeEngine::chunk(std::uint32_t addr, const char* magic) const
{
    static const char kScei[] = "SCEI";
    for (unsigned i = 0; i < 4; ++i) {
        std::uint8_t a = 0, b = 0;
        if (!readByte(addr + i, a) || !readByte(addr + 4 + i, b)) return false;
        if (a != static_cast<std::uint8_t>(kScei[3 - i]) || b != static_cast<std::uint8_t>(magic[3 - i])) return false;
    }
    return true;
}

void SeEngine::reset(State& st)
{
    st = State{};
    for (auto& l : st.loops) l = {0xFF, 0xFF};
}

std::int32_t SeEngine::load(unsigned player, std::uint32_t address)
{
    if (player >= instances_.size()) return -1;
    Instance& in = instances_[player];
    // 0x04B8-0x05C4: the instance and all 32 states are reset first.
    in = Instance{};
    for (auto& st : in.states) reset(st);
    // 0x05D0: Vers at the address, Sequ at Vers +8, the SeSq chunk at Sequ +0x18 (-1: none).
    std::uint32_t off = 0, sesqOff = 0;
    if (!chunk(address, "Vers") || !readWord(address + 8, off)) return -1;
    const std::uint32_t sequ = address + off;
    if (!chunk(sequ, "Sequ") || !readWord(sequ + 0x18, sesqOff) || sesqOff == kNone) return -1;
    const std::uint32_t sesq = address + sesqOff;
    if (!chunk(sesq, "Sesq")) return -1;
    // 0x06B0: the SeSq header's volume, pan and tempo (chunk +0x14).
    if (!readByte(sesq + 0x14, in.chunkVol) || !readByte(sesq + 0x15, in.chunkPan) ||
        !readHalf(sesq + 0x16, in.chunkTempo))
        return -1;
    in.sesq = sesq;
    in.loaded = true;
    in.flags = 1; // 0x06FC
    return 0;
}

std::int32_t SeEngine::select(unsigned player, std::uint8_t set, std::uint8_t seq)
{
    if (!valid(player)) return -1; // 0x27F0
    Instance& in = instances_[player];
    // 0x2248: the first free id after the last one chosen (round robin over all instances).
    std::uint32_t id = lastId_ + 1;
    if (id >= kStates) id = 0;
    unsigned tried = 0;
    while (tried < kStates && (in.allocated & (1u << id)) != 0) {
        if (++id >= kStates) id = 0;
        ++tried;
    }
    if (tried >= kStates) return -1;
    lastId_ = id;
    // 0x22B4: set and sequence offsets (relative to the SeSq chunk; -1 = none).
    const std::uint32_t c = in.sesq;
    std::uint32_t maxSet = 0, hdr = 0, setOff = 0, maxSeq = 0, setHdr = 0, seqOff = 0, seqHdr = 0;
    if (!readWord(c + 0xC, maxSet) || maxSet < set) return -1;
    if (!readWord(c + 0x10, hdr) || !readWord(c + 0x10 + hdr + 4u * set, setOff) || setOff == kNone) return -1;
    const std::uint32_t s = c + setOff;
    if (!readWord(s, maxSeq) || maxSeq < seq) return -1;
    if (!readWord(s + 4, setHdr) || !readWord(s + 4 + setHdr + 4u * seq, seqOff) || seqOff == kNone) return -1;
    const std::uint32_t q = c + seqOff;
    if (!readWord(q, seqHdr) || seqHdr == kNone) return -1;
    State& st = in.states[id];
    in.allocated |= 1u << id;
    reset(st);
    st.set = static_cast<std::int8_t>(set);
    st.seq = static_cast<std::int8_t>(seq);
    st.seqAddr = q;
    st.data = q + seqHdr;
    std::uint8_t b = 0;
    std::uint16_t h = 0;
    if (readByte(s + 8, b)) st.vol[2] = b; // set header {vol, pan, tempo} at +8
    if (readByte(s + 9, b)) st.pan[2] = b;
    if (readHalf(s + 0xA, h)) st.tempo[2] = h;
    if (readByte(q + 4, b)) st.vol[0] = b; // sequence header {vol, pan, tempo, length} at +4
    if (readByte(q + 5, b)) st.pan[0] = b;
    if (readHalf(q + 6, h)) st.tempo[0] = h;
    readWord(q + 8, st.length);
    rewind(in, st);
    st.flags = 1;
    if (in.flags == 0) in.flags = 1;
    return static_cast<std::int32_t>(id);
}

// 0x1D60
void SeEngine::rewind(Instance& in, State& st)
{
    st.flags = 0;
    st.time = 0;
    st.next = 0;
    st.tickLength = 0;
    st.cursor = st.data;
    st.vol[1] = st.vol[0];
    st.vol[3] = st.vol[2];
    st.pan[1] = st.pan[0];
    st.pan[3] = st.pan[2];
    st.tempo[1] = st.tempo[0];
    for (auto& l : st.loops) l = {0xFF, 0xFF};
    // 0x07F4: each step multiplies and divides by 1000 in 32 bits.
    std::uint32_t t = static_cast<std::uint32_t>(st.tempo[0]) * st.tempo[1] / 1000u;
    t = t * st.tempo[2] / 1000u;
    t = t * st.tempo[3] / 1000u;
    t = t * in.chunkTempo / 1000u;
    t = t * in.tempo / 1000u;
    st.tickLength = t ? 128000000u / t : 0; // MODSESQ breaks on a zero tempo
    // 0x08BC: the first delta.
    std::uint32_t delta = 0;
    std::uint8_t b = 0;
    do {
        if (!readByte(st.cursor, b)) break;
        ++st.cursor;
        delta = (delta << 7) + (b & 0x7F);
    } while (b & 0x80);
    st.next += delta;
}

std::int32_t SeEngine::control(unsigned player, std::uint32_t id, std::uint32_t mode)
{
    if (!valid(player) || id >= kStates) return -1;
    Instance& in = instances_[player];
    const std::uint32_t bit = 1u << id;
    if ((in.allocated & bit) == 0) return -1;
    State& st = in.states[id];
    switch (mode & 0xFF) {
    case 1: // 0x1EF4
        if ((st.flags & 3) != 1) return -1;
        if (st.flags & 4) {
            rewind(in, st);
            st.flags = 1;
        }
        st.flags |= (mode & 0x100) ? 0x102u : 2u;
        in.playing |= bit;
        in.flags |= 2;
        return 0;
    case 0: // 0x1F74
        if ((st.flags & 2) == 0) return 0;
        silence(player, in, id);
        finish(player, in, id, (st.flags & 0x100) != 0);
        return 0;
    case 2: // 0x1FA8
        silence(player, in, id);
        if (st.flags & 2) finish(player, in, id, (st.flags & 0x100) != 0);
        return 0;
    default:
        return 0;
    }
}

// 0x1FD8 / 0x1BF8: no longer playing; freed when asked.
void SeEngine::finish(unsigned, Instance& in, unsigned id, bool freeState)
{
    const std::uint32_t bit = 1u << id;
    State& st = in.states[id];
    in.playing &= ~bit;
    st.flags &= ~2u;
    if (in.playing == 0) in.flags &= ~2u;
    if (!freeState) return;
    in.allocated &= ~bit;
    reset(st);
    if (in.allocated == 0) in.flags &= ~1u;
}

std::int32_t SeEngine::release(unsigned player, std::uint32_t id)
{
    if (!valid(player) || id >= kStates) return -1;
    Instance& in = instances_[player];
    const std::uint32_t bit = 1u << id;
    if ((in.allocated & bit) == 0 || (in.playing & bit) != 0) return -1;
    in.allocated &= ~bit;
    reset(in.states[id]);
    if (in.allocated == 0) in.flags &= ~1u;
    return 0;
}

std::int32_t SeEngine::flags(unsigned player, std::uint32_t id) const
{
    if (!valid(player) || id >= kStates) return -1;
    const Instance& in = instances_[player];
    if ((in.allocated & (1u << id)) == 0) return -1;
    return static_cast<std::int32_t>(in.states[id].flags);
}

void SeEngine::tick(std::uint32_t intervalMicros)
{
    const std::uint32_t inc = intervalMicros << 7; // MODSESQ .bss 0x2B70, set by export 4
    for (unsigned p = 0; p < instances_.size(); ++p) {
        Instance& in = instances_[p];
        if (!in.loaded || (in.flags & 2) == 0) continue;
        // 0x1AEC
        for (unsigned id = 0; id < kStates; ++id) {
            if ((in.allocated & (1u << id)) == 0) continue;
            State& st = in.states[id];
            if ((st.flags & 2) == 0) continue;
            std::uint32_t acc = st.acc + inc;
            for (;;) {
                if (process(p, in, id) == 0) {
                    if ((st.flags & 4) == 0) silence(p, in, id); // ended without 0xFF
                    finish(p, in, id, (st.flags & 0x100) != 0);
                    if (in.allocated & (1u << id)) st.acc = 0;
                    break;
                }
                if (st.tickLength == 0 || acc < st.tickLength) {
                    st.acc = acc;
                    break;
                }
                acc -= st.tickLength;
                ++st.time;
            }
        }
    }
}

std::uint8_t SeEngine::velocity(const Instance& in, const State& st, std::uint8_t v) const
{
    std::uint32_t r = div16129(static_cast<std::uint32_t>(v) * in.vol * in.chunkVol);
    r = div16129(r * st.vol[3] * st.vol[1]);
    return static_cast<std::uint8_t>(r >= 0x80 ? 0x7F : r);
}

std::uint8_t SeEngine::panning(const Instance& in, const State& st) const
{
    int p = 0x40 + static_cast<std::int8_t>(in.pan) + static_cast<std::int8_t>(in.chunkPan) +
            static_cast<std::int8_t>(st.pan[3]) + static_cast<std::int8_t>(st.pan[1]) - 0x100;
    if (p >= 0x80) p = 0x7F;
    else if (p < -0x7F) p = -0x7F;
    return static_cast<std::uint8_t>(static_cast<std::int8_t>(p));
}

void SeEngine::send(unsigned player, Instance& in, unsigned id, std::uint32_t port, std::uint32_t packetId,
                    std::vector<std::uint8_t> msg, unsigned length)
{
    (void)in;
    if (port == 0xFF || id >= kStates) return; // 0x0AE4
    msg.resize(length, 0);
    ++sent_;
    if (sink_) sink_(SeMessage{player, port, packetId, std::move(msg)});
}

void SeEngine::silence(unsigned player, Instance& in, unsigned id)
{
    const State& st = in.states[id];
    const std::uint32_t pid = st.id != kNone ? st.id : (in.port & 0xFF) | ((player & 0xFF) << 8) | (id << 16) | 0xF1000000u;
    send(player, in, id, in.port, pid, {0xC0, 0x1F}, 2);
}

int SeEngine::process(unsigned player, Instance& in, unsigned id)
{
    State& st = in.states[id];
    if (st.time < st.next) return 1;
    const std::uint32_t ownId =
        st.id != kNone ? st.id : (in.port & 0xFF) | ((player & 0xFF) << 8) | (id << 16) | 0xF1000000u;
    auto fail = [&](const char* what, std::uint32_t v) {
        if (log_) log_(hex(what, v));
        return 0;
    };
    for (;;) {
        std::uint8_t status = 0;
        if (!readByte(st.cursor, status)) return fail("MODSESQ: sequence read outside IOP RAM at", st.cursor);
        ++st.cursor;
        if ((status & 0x80) == 0) return 0; // 0x0D18: running status is not supported
        std::vector<std::uint8_t> msg{status};
        unsigned length = 0;
        bool ok = true;
        // Copies n bytes from the cursor into the message.
        auto copy = [&](unsigned n) {
            for (unsigned i = 0; i < n; ++i) {
                std::uint8_t b = 0;
                if (!readByte(st.cursor, b)) {
                    ok = false;
                    return;
                }
                ++st.cursor;
                msg.push_back(b);
            }
        };
        // 0x0900: copies a variable-length number; the byte count.
        auto varlen = [&]() {
            unsigned n = 0;
            std::uint8_t b = 0;
            do {
                if (!readByte(st.cursor, b)) {
                    ok = false;
                    return n;
                }
                ++st.cursor;
                msg.push_back(b);
                ++n;
            } while (b & 0x80);
            return n;
        };
        bool jumpToStatus = false;
        switch (status & 0xF0) {
        case 0x90:
        case 0xA0: { // 0x0D8C: hi, lo, velocity (scaled), then the pan
            copy(2);
            std::uint8_t v = 0;
            if (!readByte(st.cursor, v)) ok = false;
            ++st.cursor;
            msg.push_back(velocity(in, st, v));
            msg.push_back(panning(in, st));
            length = 7;
            break;
        }
        case 0xB0: { // 0x0E48: control number at cursor +2, jump table at .rodata 0x2A80
            std::uint8_t ctl = 0;
            if (!readByte(st.cursor + 2, ctl)) return fail("MODSESQ: sequence read outside IOP RAM at", st.cursor);
            switch (ctl) {
            case 0x00: case 0x01: { copy(3); unsigned n = varlen(); copy(1); length = n + 6; break; }
            case 0x02: copy(3); length = 4; break;
            case 0x03: case 0x04: { copy(3); unsigned n = varlen(); copy(2); length = n + 6; break; }
            case 0x05: case 0x20: case 0x21: copy(4); length = 6; break;
            case 0x06: case 0x0A: case 0x0B: { copy(3); unsigned n = varlen(); unsigned m = varlen(); length = n + m + 4; break; }
            case 0x07: { // velocity scaled like a note's
                copy(3);
                unsigned n = varlen();
                std::uint8_t v = 0;
                if (!readByte(st.cursor, v)) ok = false;
                ++st.cursor;
                msg.push_back(velocity(in, st, v));
                length = n + 6;
                break;
            }
            case 0x0C: case 0x0D: { copy(3); unsigned n = varlen(); copy(1); length = n + 6; break; }
            case 0x0E: case 0x0F: { copy(3); unsigned n = varlen(); copy(2); length = n + 6; break; }
            case 0x10: case 0x11: copy(5); length = 6; break;
            case 0x12: case 0x22: { copy(3); unsigned n = varlen(); length = n + 4; break; }
            default: return fail("MODSESQ: unknown control change, ends the sequence:", ctl); // 0x1318
            }
            break;
        }
        case 0xC0: { // 0x1358: subcommand at the cursor
            std::uint8_t sub = 0;
            if (!readByte(st.cursor, sub)) return fail("MODSESQ: sequence read outside IOP RAM at", st.cursor);
            if (sub == 0x00 || sub == 0x01) { // 0x13EC: loop {id, offset (LE16), count}
                std::uint8_t b[5] = {};
                for (auto& x : b) {
                    if (!readByte(st.cursor, x)) return fail("MODSESQ: sequence read outside IOP RAM at", st.cursor);
                    ++st.cursor;
                }
                const std::uint8_t loopId = b[1], count = b[4];
                const std::uint32_t target = static_cast<std::uint32_t>(b[2]) | (static_cast<std::uint32_t>(b[3]) << 8);
                std::array<std::uint8_t, 2>* e = nullptr;
                for (auto& l : st.loops)
                    if (l[0] == loopId) { e = &l; break; }
                bool jump = false;
                if (!e) {
                    for (auto& l : st.loops)
                        if (l[0] == 0xFF) { e = &l; break; }
                    if (e) {
                        *e = {loopId, count};
                        jump = true;
                    } else if (log_) {
                        log_("MODSESQ: loop table full");
                    }
                } else if ((*e)[1] == 0) {
                    jump = true; // endless
                } else if (--(*e)[1] == 0) {
                    *e = {0xFF, 0xFF};
                } else {
                    jump = true;
                }
                if (jump) {
                    st.cursor = st.seqAddr + target;
                    if (sub == 1) jumpToStatus = true; // 0x14D8: the target is a status byte
                }
            } else if (sub == 0x10) {
                copy(7);
                length = 8;
            } else if (sub == 0x11 || sub == 0x12) {
                copy(4);
                length = 6;
            } else if (sub == 0x13) {
                copy(5);
                length = 6;
            } else if (sub == 0x1F) { // 0x172C: silence the states playing {set, seq}
                std::uint8_t setNo = 0, seqNo = 0;
                if (!readByte(st.cursor + 1, setNo) || !readByte(st.cursor + 2, seqNo))
                    return fail("MODSESQ: sequence read outside IOP RAM at", st.cursor);
                st.cursor += 3;
                for (unsigned i = 0; i < kStates; ++i) {
                    if ((in.allocated & (1u << i)) == 0) continue;
                    const State& o = in.states[i];
                    if (o.set != static_cast<std::int8_t>(setNo) || static_cast<std::int32_t>(o.set) != setNo) continue;
                    if (o.seq != static_cast<std::int8_t>(seqNo) || static_cast<std::int32_t>(o.seq) != seqNo) continue;
                    const std::uint32_t pid = 0xF1000000u | (i << 16) | ((player & 0xFF) << 8) | (in.port & 0xFF);
                    send(player, in, id, in.port, pid, {status, sub}, 2);
                }
            } else if (sub == 0x20 || sub == 0x30) {
                copy(3);
                length = 4;
            } else if (sub == 0x31) {
                copy(1);
                unsigned n = varlen();
                copy(2);
                length = n + 4;
            } else if (sub == 0x7F) {
                ++st.cursor; // 0x1958
            }
            // Other subcommands: nothing, and the cursor stays on them (0x19C0).
            break;
        }
        case 0xF0:
            if (status == 0xFF) { // 0x1960: end
                st.flags |= 4;
                return 0;
            }
            break;
        default: // 0x1980: 0x80, 0xD0, 0xE0
            return fail("MODSESQ: unknown sequence status, ends the sequence:", status);
        }
        if (!ok) return fail("MODSESQ: sequence read outside IOP RAM at", st.cursor);
        if (length) send(player, in, id, in.port, ownId, std::move(msg), length);
        if (!jumpToStatus) { // 0x19F8: the next delta
            std::uint32_t delta = 0;
            std::uint8_t b = 0;
            do {
                if (!readByte(st.cursor, b)) return fail("MODSESQ: sequence read outside IOP RAM at", st.cursor);
                ++st.cursor;
                delta = (delta << 7) + (b & 0x7F);
            } while (b & 0x80);
            st.next += delta;
        }
        if (st.time < st.next) return 1;
    }
}

} // namespace p3fes::sk
