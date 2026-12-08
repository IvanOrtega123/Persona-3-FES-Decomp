// Builds synthetic SQ sequence data (Vers, Sequ and SeSq chunks, docs/sound-replacement.md) for
// the Standard Kit tests. No game data.
#pragma once

#include <cstdint>
#include <vector>

namespace sqtest {

struct Seq {
    std::uint8_t vol = 0x7F, pan = 0x40;
    std::uint16_t tempo = 1000;
    std::vector<std::uint8_t> data;
};
struct Set {
    std::uint8_t vol = 0x7F, pan = 0x40;
    std::uint16_t tempo = 1000;
    std::vector<Seq> seqs; // an empty data vector with `missing` = offset -1
    std::vector<bool> missing;
};

inline void put32(std::vector<std::uint8_t>& b, std::size_t at, std::uint32_t v)
{
    if (b.size() < at + 4) b.resize(at + 4);
    for (int i = 0; i < 4; ++i) b[at + i] = static_cast<std::uint8_t>(v >> (8 * i));
}
inline void magic(std::vector<std::uint8_t>& b, std::size_t at, const char* name)
{
    const char scei[] = "SCEI";
    if (b.size() < at + 8) b.resize(at + 8);
    for (int i = 0; i < 4; ++i) {
        b[at + i] = static_cast<std::uint8_t>(scei[3 - i]);
        b[at + 4 + i] = static_cast<std::uint8_t>(name[3 - i]);
    }
}

// The SQ file: Vers at 0, Sequ at 0x10, SeSq at 0x30.
inline std::vector<std::uint8_t> build(const std::vector<Set>& sets, std::uint8_t chunkVol = 0x7F,
                                       std::uint16_t chunkTempo = 1000)
{
    std::vector<std::uint8_t> b(0x30, 0);
    magic(b, 0, "Vers");
    put32(b, 8, 0x10);
    magic(b, 0x10, "Sequ");
    put32(b, 0x18, 0x20);
    for (std::size_t i = 0x20; i < 0x30; i += 4) put32(b, i, 0xFFFFFFFFu);
    put32(b, 0x28, 0x30);
    put32(b, 0x2C, 0xFFFFFFFFu);
    const std::size_t c = 0x30;
    magic(b, c, "Sesq");
    put32(b, c + 0xC, static_cast<std::uint32_t>(sets.size() - 1));
    put32(b, c + 0x10, 0x10);
    b.resize(c + 0x20, 0xFF);
    b[c + 0x14] = chunkVol;
    b[c + 0x15] = 0x40;
    b[c + 0x16] = static_cast<std::uint8_t>(chunkTempo);
    b[c + 0x17] = static_cast<std::uint8_t>(chunkTempo >> 8);
    const std::size_t table = c + 0x20;
    b.resize(table + 4 * sets.size());
    for (std::size_t s = 0; s < sets.size(); ++s) {
        const std::size_t so = b.size();
        put32(b, table + 4 * s, static_cast<std::uint32_t>(so - c));
        const Set& set = sets[s];
        put32(b, so, static_cast<std::uint32_t>(set.seqs.size() - 1));
        put32(b, so + 4, 0xC);
        b.resize(so + 0x10, 0xFF);
        b[so + 8] = set.vol;
        b[so + 9] = set.pan;
        b[so + 0xA] = static_cast<std::uint8_t>(set.tempo);
        b[so + 0xB] = static_cast<std::uint8_t>(set.tempo >> 8);
        const std::size_t st = so + 0x10;
        b.resize(st + 4 * set.seqs.size());
        for (std::size_t q = 0; q < set.seqs.size(); ++q) {
            if (q < set.missing.size() && set.missing[q]) {
                put32(b, st + 4 * q, 0xFFFFFFFFu);
                continue;
            }
            const Seq& seq = set.seqs[q];
            const std::size_t qo = b.size();
            put32(b, st + 4 * q, static_cast<std::uint32_t>(qo - c));
            put32(b, qo, 0x10);
            b.resize(qo + 0x10, 0xFF);
            b[qo + 4] = seq.vol;
            b[qo + 5] = seq.pan;
            b[qo + 6] = static_cast<std::uint8_t>(seq.tempo);
            b[qo + 7] = static_cast<std::uint8_t>(seq.tempo >> 8);
            put32(b, qo + 8, static_cast<std::uint32_t>(seq.data.size()));
            b.insert(b.end(), seq.data.begin(), seq.data.end());
        }
    }
    put32(b, c + 8, static_cast<std::uint32_t>(b.size() - c));
    return b;
}

// The file placed in a zeroed IOP RAM image at `address`.
inline std::vector<std::uint8_t> iopWith(const std::vector<std::uint8_t>& file, std::uint32_t address,
                                         std::size_t size = 0x200000)
{
    std::vector<std::uint8_t> ram(size, 0);
    for (std::size_t i = 0; i < file.size(); ++i) ram[address + i] = file[i];
    return ram;
}

} // namespace sqtest
