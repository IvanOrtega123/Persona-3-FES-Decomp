// Native model of MODSESQ.IRX, Sony's SE sequence interpreter that SKSESQ drives
// (docs/sound-replacement.md, "SE sequences"). Offsets are in the .text of cdrom0:\LIB31\MODSESQ.IRX.
//
// Fact: MODSESQ keeps one instance (0xA48 bytes) per SKSESQ player. An instance holds the
// sequence data it was loaded with (export 6, 0x0440) and up to 32 sequence states of 0x4C bytes.
// Export 7 (0x21F8) picks a set and sequence and returns the state's id, export 9 (0x1E20) starts
// (mode 1), stops (0) or silences (2) it, export 8 (0x24A4) frees it. The tick (export 5, 0x0730,
// called by SKSESQ on every SKSOUND tick) advances every playing state and writes the MIDI-like
// messages it meets to the player's output buffer as SE packets: 0xFE, 1, a 4-byte id, then the
// message. SKHSYNTH's synth (MODHSYN) reads those packets; that half is not modelled here.
//
// Timing (Fact): each tick adds (SKSOUND tick interval in microseconds) << 7 to a state's
// accumulator; a sequence tick costs 128,000,000 / tempo, where tempo is the product of the
// state's four tempo words, the SeSq chunk's tempo and the instance's tempo, each /1000 (0x07F4).
// At tempo 1000 a sequence tick is 1 ms.
//
// Not modelled: the output buffer's capacity (0x09AC drops a packet that does not fit; the native
// sink takes every message), the set-to-port table at instance +0x10 (no export that fills it is
// used; the port is the instance's default, the SKSESQ player), and export 13 (sets a state's id
// word +0x38) and 14.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace p3fes::sk {

// One message MODSESQ sends to the synth.
struct SeMessage {
    std::uint32_t player = 0; // the SKSESQ player (instance)
    std::uint32_t port = 0;   // output port: the instance's default, the player
    std::uint32_t id = 0;     // packet bytes 2-5, little-endian
    std::vector<std::uint8_t> bytes; // the message, `length` bytes as 0x09AC copies them (zero-padded)
};

class SeEngine {
public:
    static constexpr unsigned kStates = 32;
    using Sink = std::function<void(const SeMessage&)>;
    using Log = std::function<void(const std::string&)>;

    // One sequence state (0x4C bytes at instance +0xC8 + id * 0x4C).
    struct State {
        std::uint32_t length = 0;                 // +0x00 seq data length
        std::int8_t set = -1, seq = -1;           // +0x04, +0x05
        std::uint32_t seqAddr = 0, data = 0;      // +0x08, +0x0C (IOP addresses)
        std::uint32_t cursor = 0;                 // +0x10
        std::uint32_t flags = 0;                  // +0x14: 1 selected, 2 playing, 4 ended, 0x100 free at end
        std::uint32_t time = 0;                   // +0x18 sequence ticks
        std::array<std::uint8_t, 4> vol{0x7F, 0x7F, 0x7F, 0x7F}; // +0x1C seq, copy, set, copy
        std::array<std::uint8_t, 4> pan{0x40, 0x40, 0x40, 0x40}; // +0x20
        std::array<std::uint16_t, 4> tempo{1000, 1000, 1000, 1000}; // +0x24 seq, copy, set, +0x2A
        std::uint32_t acc = 0, next = 0, tickLength = 0; // +0x2C, +0x30, +0x34
        std::uint32_t id = 0xFFFFFFFFu;           // +0x38
        std::array<std::array<std::uint8_t, 2>, 8> loops{}; // +0x3C {loop id, count}, 0xFF free
    };

    // An instance; `player` is its SKSESQ player.
    struct Instance {
        bool loaded = false;
        std::uint32_t flags = 0;                  // +0x08: 1 a state selected, 2 one playing
        std::uint8_t vol = 0x7F, pan = 0x40;      // +0x04, +0x05
        std::uint16_t tempo = 1000;               // +0x06
        std::uint32_t port = 0xFF;                // +0x0C (SKSESQ sets the player)
        std::uint32_t sesq = 0;                   // block +0x04: the SeSq chunk's IOP address
        std::uint8_t chunkVol = 0x7F, chunkPan = 0x40; // block +0x10/+0x11 (copies of +0x0C/+0x0D)
        std::uint16_t chunkTempo = 1000;          // block +0x0E
        std::uint32_t allocated = 0, playing = 0; // block +0x14, +0x18 masks by id
        std::array<State, kStates> states{};
    };

    SeEngine(unsigned players, std::span<const std::uint8_t> iopRam, Log log = {});

    void setSink(Sink sink) { sink_ = std::move(sink); }

    // Export 6: loads the sequence data at `address` into the player's instance (0 or -1).
    std::int32_t load(unsigned player, std::uint32_t address);
    // Export 7: selects set and sequence; the state's id, or -1.
    std::int32_t select(unsigned player, std::uint8_t set, std::uint8_t seq);
    // Export 9: mode 1 (bit 8: free at its end) starts, 0 stops, 2 silences; 0 or -1.
    std::int32_t control(unsigned player, std::uint32_t id, std::uint32_t mode);
    // Export 8: frees a state that is not playing; 0 or -1.
    std::int32_t release(unsigned player, std::uint32_t id);
    // Export 10 (0x267C): a selected state's flags, or -1. Exports 11 (0x26F0) and 12 (0x276C)
    // return its bit 1 (playing) and bit 2 (ended) the same way.
    [[nodiscard]] std::int32_t flags(unsigned player, std::uint32_t id) const;
    // Export 5: one SKSOUND tick of `intervalMicros`.
    void tick(std::uint32_t intervalMicros);

    [[nodiscard]] const Instance& instance(unsigned player) const { return instances_.at(player); }
    Instance& instance(unsigned player) { return instances_.at(player); }
    [[nodiscard]] std::uint64_t messagesSent() const noexcept { return sent_; }

private:
    bool valid(unsigned player) const { return player < instances_.size() && instances_[player].loaded; }
    void rewind(Instance& in, State& st);
    void reset(State& st);
    void finish(unsigned player, Instance& in, unsigned id, bool freeState);
    // 0x0C9C: plays the events due; 0 when the sequence ended (or failed), 1 otherwise.
    int process(unsigned player, Instance& in, unsigned id);
    void send(unsigned player, Instance& in, unsigned id, std::uint32_t port, std::uint32_t packetId,
              std::vector<std::uint8_t> msg, unsigned length);
    void silence(unsigned player, Instance& in, unsigned id); // 0x1A48: C0 1F for the state's id
    std::uint8_t velocity(const Instance& in, const State& st, std::uint8_t v) const;
    std::uint8_t panning(const Instance& in, const State& st) const;

    bool readByte(std::uint32_t addr, std::uint8_t& out) const;
    bool readWord(std::uint32_t addr, std::uint32_t& out) const;
    bool readHalf(std::uint32_t addr, std::uint16_t& out) const;
    bool chunk(std::uint32_t addr, const char* magic) const;

    std::span<const std::uint8_t> iop_;
    Log log_;
    Sink sink_;
    std::vector<Instance> instances_;
    std::uint32_t lastId_ = 0; // MODSESQ .bss 0x2B60, shared by all instances
    std::uint64_t sent_ = 0;
};

} // namespace p3fes::sk
