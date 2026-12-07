// VIF1: the VIFcode stream from DMA channel 1 and the VIF1 FIFO (docs/graphics-compatibility.md).
//
// Fact (EE User's Manual ch. 6 "VIF", ps2tek "VIF"): a VIFcode is 32 bits: IMMEDIATE 15:0,
// NUM 23:16, CMD 30:24, i (interrupt) 31. Commands: NOP 00, STCYCL 01, OFFSET 02, BASE 03, ITOP 04,
// STMOD 05, MSKPATH3 06, MARK 07, FLUSHE 10, FLUSH 11, FLUSHA 13, MSCAL 14, MSCALF 15, MSCNT 17,
// STMASK 20 (+1 word), STROW 30 (+4), STCOL 31 (+4), MPG 4A (+NUM 64-bit words, 0 = 256, loaded at
// IMMEDIATE * 8 bytes in micro memory), DIRECT 50 / DIRECTHL 51 (+IMMEDIATE quadwords, 0 = 65536,
// to GIF PATH2), UNPACK 60-7F (m 4, vn 3:2, vl 1:0; IMMEDIATE = ADDR 9:0, USN 14, FLG 15).
//
// Modelled: the stream is cut into commands with their exact data sizes, register-setting
// commands, MPG into VU1 micro memory, DIRECT/DIRECTHL into PATH2, UNPACK into VU1 data memory
// (every vn/vl format, CYCLE skipping and filling writes, STMOD offset/difference, STMASK, FLG
// with TOPS), the VU1 double buffer (BASE/OFFSET/TOPS/TOP/DBF, ITOP/ITOPS) and MSCAL/MSCALF/MSCNT,
// which run the VU1 microprogram to its end at once (vu::VuMicro); its XGKICKs feed GIF PATH1.
// Decision: everything is synchronous: a microprogram finishes before the next VIFcode is read,
// so FLUSH*/MSCALF waits are already satisfied and STAT never shows VEW/VGW.
// Unknown (Decision taken, docs/graphics-compatibility.md): the lanes V2 (z, w) and V3 (w) leave
// undefined are written as (x, y) and 0; the lanes of filling-write cycles with no data take ROW.
// Not modelled (reported through unsupported() and counted in skipped()): the interrupt bit.
#pragma once

#include "p3fes/dma/channels.hpp"
#include "p3fes/graphics/gif_unit.hpp"
#include "p3fes/runtime/guest_memory.hpp"
#include "p3fes/vu/vu_micro.hpp"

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
    explicit Vif1(GifUnit& gif);

    // Register block at kVif1RegBase.
    [[nodiscard]] const char* name() const noexcept override { return "vif1"; }
    runtime::U128 read(const runtime::MmioAccess& access) override;
    void write(const runtime::MmioAccess& access, runtime::U128 value) override;

    void receive(std::span<const runtime::U128> qwords) override;
    void receiveTag(std::uint64_t upper) override;
    void word(std::uint32_t w);

    [[nodiscard]] const std::vector<std::uint8_t>& microMemory() const noexcept { return vu1_.micro(); }
    [[nodiscard]] const std::vector<std::uint8_t>& dataMemory() const noexcept { return vu1_.data(); }
    [[nodiscard]] vu::VuMicro& vu1() noexcept { return vu1_; }
    [[nodiscard]] std::uint32_t tops() const noexcept { return tops_; }
    [[nodiscard]] std::uint32_t top() const noexcept { return top_; }
    [[nodiscard]] std::uint64_t unpacks() const noexcept { return unpacks_; }
    [[nodiscard]] std::uint64_t kicks() const noexcept { return kicks_; }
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
    void startProgram(std::uint32_t pc);
    void unpackWord(std::uint32_t w);
    void unpackWrite(const std::uint8_t* bytes);
    [[nodiscard]] bool unpackCycleHasData() const noexcept;
    void xgkick(std::uint32_t address);

    GifUnit& gif_;
    vu::VuMicro vu1_{16384};
    // UNPACK in progress.
    std::uint32_t upAddr_ = 0, upNum_ = 0, upDone_ = 0, upBits_ = 0;
    bool upUsn_ = false, upMask_ = false;
    std::array<std::uint8_t, 32> upBuf_{}; // data bytes not yet forming a whole vector
    unsigned upLen_ = 0;
    // Current command and its remaining data words.
    std::uint32_t code_ = 0;
    std::uint32_t left_ = 0;
    std::uint32_t pos_ = 0; // words of data received for the current command
    std::array<std::uint32_t, 4> qw_{};
    std::uint32_t mpgAddr_ = 0;
    // Registers.
    std::uint32_t cycle_ = 0, mode_ = 0, mask_ = 0, mark_ = 0, err_ = 0, base_ = 0, ofst_ = 0, itops_ = 0;
    std::uint32_t lastCode_ = 0;
    std::uint32_t tops_ = 0, top_ = 0, itop_ = 0;
    bool dbf_ = false;
    std::uint64_t unpacks_ = 0, kicks_ = 0;
    std::array<std::uint32_t, 4> row_{}, col_{};
    bool mskPath3_ = false;
    std::optional<std::string> unsupported_;
    std::map<std::string, std::uint64_t> skipped_;
};

} // namespace p3fes::graphics
