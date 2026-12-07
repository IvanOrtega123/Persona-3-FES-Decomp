// VIF1: the VIFcode stream from DMA channel 1 and the VIF1 FIFO (docs/graphics-compatibility.md).
//
// Fact (EE User's Manual ch. 6 "VIF", ps2tek "VIF"): a VIFcode is 32 bits: IMMEDIATE 15:0,
// NUM 23:16, CMD 30:24, i (interrupt) 31. Commands: NOP 00, STCYCL 01, OFFSET 02, BASE 03, ITOP 04,
// STMOD 05, MSKPATH3 06, MARK 07, FLUSHE 10, FLUSH 11, FLUSHA 13, MSCAL 14, MSCALF 15, MSCNT 17,
// STMASK 20 (+1 word), STROW 30 (+4), STCOL 31 (+4), MPG 4A (+NUM 64-bit words, 0 = 256, loaded at
// IMMEDIATE * 8 bytes in micro memory), DIRECT 50 / DIRECTHL 51 (+IMMEDIATE quadwords, 0 = 65536,
// to GIF PATH2), UNPACK 60-7F (vn 3:2, vl 1:0, size from NUM and CYCLE.CL/WL).
//
// Modelled: the stream is cut into commands with their exact data sizes (so the stream stays in
// step), register-setting commands, MPG into VU1 micro memory, DIRECT/DIRECTHL into PATH2.
// Not modelled, reported through unsupported() with a count per command (the data is skipped by
// its exact size): UNPACK into VU1 data memory, MSCAL/MSCALF/MSCNT (no VU1 execution), the
// interrupt bit. FLUSH* complete at once because nothing runs asynchronously here.
// Decision: VU1 micro (16 KB) and data (16 KB) memories are held here until runtime/vu owns VU1.
#pragma once

#include "p3fes/dma/channels.hpp"
#include "p3fes/graphics/gif_unit.hpp"
#include "p3fes/runtime/guest_memory.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace p3fes::graphics {

inline constexpr std::uint32_t kVif1RegBase = 0x10003C00u;
inline constexpr std::uint32_t kVif1RegSize = 0x180u;
inline constexpr std::uint32_t kVif1FifoBase = 0x10005000u;
inline constexpr std::uint32_t kVif1FifoSize = 0x1000u;

// Data words a VIFcode takes after itself, given the CYCLE register (CL 7:0, WL 15:8).
[[nodiscard]] std::uint32_t vifDataWords(std::uint32_t code, std::uint32_t cycle) noexcept;

class Vif1 final : public runtime::MmioDevice, public dma::ChannelSink {
public:
    explicit Vif1(GifUnit& gif) : gif_(gif), micro_(16384, 0), data_(16384, 0) {}

    // Register block at kVif1RegBase.
    [[nodiscard]] const char* name() const noexcept override { return "vif1"; }
    runtime::U128 read(const runtime::MmioAccess& access) override;
    void write(const runtime::MmioAccess& access, runtime::U128 value) override;

    void receive(std::span<const runtime::U128> qwords) override;
    void receiveTag(std::uint64_t upper) override;
    void word(std::uint32_t w);

    [[nodiscard]] const std::vector<std::uint8_t>& microMemory() const noexcept { return micro_; }
    [[nodiscard]] const std::optional<std::string>& unsupported() const noexcept { return unsupported_; }
    // VIFcodes not carried out, by command name (UNPACK, MSCAL, interrupt bit, unknown ...).
    [[nodiscard]] const std::map<std::string, std::uint64_t>& skipped() const noexcept { return skipped_; }
    [[nodiscard]] std::uint32_t cycle() const noexcept { return cycle_; }
    [[nodiscard]] bool path3Masked() const noexcept { return mskPath3_; }

    // The FIFO window at kVif1FifoBase (16-byte writes push a quadword).
    class Fifo final : public runtime::MmioDevice {
    public:
        explicit Fifo(Vif1& vif) : vif_(vif) {}
        [[nodiscard]] const char* name() const noexcept override { return "vif1-fifo"; }
        runtime::U128 read(const runtime::MmioAccess&) override { return {}; }
        void write(const runtime::MmioAccess& access, runtime::U128 value) override;

    private:
        Vif1& vif_;
    };

private:
    void start(std::uint32_t code);
    void skip(const std::string& what);
    void reset();

    GifUnit& gif_;
    std::vector<std::uint8_t> micro_;
    std::vector<std::uint8_t> data_;
    // Current command and its remaining data words.
    std::uint32_t code_ = 0;
    std::uint32_t left_ = 0;
    std::uint32_t pos_ = 0; // words of data received for the current command
    std::array<std::uint32_t, 4> qw_{};
    std::uint32_t mpgAddr_ = 0;
    // Registers.
    std::uint32_t cycle_ = 0, mode_ = 0, mask_ = 0, mark_ = 0, err_ = 0, base_ = 0, ofst_ = 0, itops_ = 0;
    std::uint32_t lastCode_ = 0;
    std::array<std::uint32_t, 4> row_{}, col_{};
    bool mskPath3_ = false;
    std::optional<std::string> unsupported_;
    std::map<std::string, std::uint64_t> skipped_;
};

} // namespace p3fes::graphics
