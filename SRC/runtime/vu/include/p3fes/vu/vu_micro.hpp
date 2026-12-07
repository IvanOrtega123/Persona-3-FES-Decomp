// VU micro mode: a reference interpreter for microprograms in VU micro memory (docs/vu-architecture.md,
// "Micro mode"). Used for VU1, which the game starts through VIF1 MSCAL/MSCALF/MSCNT.
//
// Fact (VU User's Manual ch. 3-6; ps2tek "VU"): a micro instruction is 64 bits, upper word (FMAC
// operation, bits 63:32) and lower word (bits 31:0). Upper bits 63 I, 62 E, 61 M, 60 D, 59 T. With
// I set the lower word is a float loaded into the I register. E ends the program after the next
// instruction (the delay slot). Branches have one delay slot. Registers: VF0-VF31 (VF0 = 0,0,0,1),
// VI0-VI15 (16 bits, VI0 = 0), ACC, Q, P, I, R, status, MAC and clipping flags.
//
// Timing model (Decision, docs/vu-architecture.md): one instruction pair per cycle. An instruction
// waits (the cycle count jumps) until every VF it reads has been written back: FMAC and VF loads
// take 4 cycles. MAC/status/clip flags written by an FMAC instruction become visible 4 cycles
// later. Q becomes visible after the FDIV latency (DIV/SQRT 7, RSQRT 13) or at WAITQ / the next
// FDIV; P after the EFU latency or at WAITP / the next EFU op. The integer unit has no delay.
// This is what code that software-pipelines DIV and flag checks relies on; finer hazards
// (XGKICK/branch stalls, the VI write-back quirk before a branch) are not modelled.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace p3fes::vu {

struct VuVector {
    std::array<std::uint32_t, 4> f{}; // x, y, z, w as raw float bits
    friend bool operator==(const VuVector&, const VuVector&) = default;
};

struct VuRegisters {
    std::array<VuVector, 32> vf{};
    std::array<std::uint16_t, 16> vi{};
    VuVector acc{};
    std::uint32_t q = 0x3F800000u, p = 0, i = 0, r = 0x3F800000u;
    std::uint32_t status = 0, mac = 0, clip = 0;
};

class VuMicro {
public:
    // dataBytes: 4096 (VU0) or 16384 (VU1); micro memory is the same size.
    explicit VuMicro(std::size_t bytes = 16384);

    [[nodiscard]] std::vector<std::uint8_t>& micro() noexcept { return micro_; }
    [[nodiscard]] std::vector<std::uint8_t>& data() noexcept { return data_; }
    [[nodiscard]] const std::vector<std::uint8_t>& micro() const noexcept { return micro_; }
    [[nodiscard]] const std::vector<std::uint8_t>& data() const noexcept { return data_; }
    [[nodiscard]] VuRegisters& regs() noexcept { return r_; }
    [[nodiscard]] const VuRegisters& regs() const noexcept { return r_; }

    // XGKICK (VU1 only): byte address of the GIF packet in data memory.
    void setXgkick(std::function<void(std::uint32_t)> f) { xgkick_ = std::move(f); }
    // XTOP / XITOP read the VIF1 TOP and ITOP registers.
    void setTopSource(std::function<std::uint32_t()> top, std::function<std::uint32_t()> itop)
    {
        top_ = std::move(top);
        itop_ = std::move(itop);
    }

    // Runs from byte address `pc` until the E bit's delay slot completes, or `maxPairs` pairs
    // (then unsupported() says so). TPC keeps where it stopped (MSCNT continues there).
    void run(std::uint32_t pc, std::uint64_t maxPairs = 50'000'000);
    [[nodiscard]] std::uint32_t tpc() const noexcept { return tpc_; }

    [[nodiscard]] std::uint64_t programsRun() const noexcept { return programs_; }
    [[nodiscard]] std::uint64_t pairsExecuted() const noexcept { return pairs_; }
    [[nodiscard]] std::uint64_t cycles() const noexcept { return cycle_; }
    [[nodiscard]] const std::optional<std::string>& unsupported() const noexcept { return unsupported_; }

private:
    struct FlagUpdate {
        std::uint64_t ready;
        std::uint32_t mac;
        std::uint32_t zsuo; // status bits 3:0
        bool setsMac;
        bool setsClip;
        std::uint32_t clip;
    };
    struct Pending {
        bool active = false;
        std::uint64_t ready = 0;
        std::uint32_t value = 0;
        std::uint32_t statusDi = 0; // status bits 5:4 (FDIV only)
    };
    struct Write {
        bool vf = false;
        unsigned reg = 0;
        unsigned dest = 0; // lane mask, x = 8
        VuVector value{};
        bool acc = false;
    };

    void step();
    void settle();          // applies Q/P/flag updates due at cycle_
    void waitQ();
    void waitP();
    void stallFor(unsigned vf, unsigned dest);
    void upper(std::uint32_t w, Write& out, std::optional<FlagUpdate>& flags);
    bool lower(std::uint32_t w, std::uint32_t pc, Write& out);
    void note(std::string what);
    std::uint8_t* quad(std::uint32_t index) noexcept;
    void setVi(unsigned index, std::uint32_t value) noexcept
    {
        if ((index & 15u) != 0) r_.vi[index & 15u] = static_cast<std::uint16_t>(value);
    }

    std::vector<std::uint8_t> micro_;
    std::vector<std::uint8_t> data_;
    VuRegisters r_;
    std::array<std::uint64_t, 32> vfReady_{};
    std::uint64_t accReady_ = 0;
    std::vector<FlagUpdate> flagQueue_;
    Pending q_, p_;
    std::uint64_t cycle_ = 0;
    std::uint32_t pc_ = 0, tpc_ = 0;
    std::optional<std::uint32_t> branchTarget_; // taken branch: next pc after the delay slot
    bool ending_ = false, running_ = false;
    std::uint64_t programs_ = 0, pairs_ = 0;
    std::function<void(std::uint32_t)> xgkick_;
    std::function<std::uint32_t()> top_, itop_;
    std::optional<std::string> unsupported_;
};

} // namespace p3fes::vu
