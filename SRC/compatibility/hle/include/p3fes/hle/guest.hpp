// What native (C++) code sees of the guest: its memory, its registers and a way to call guest
// functions that have no native version (docs/native-game-code.md).
//
// Native replacements of game functions read and write guest memory through this interface only,
// so the PS2's 32-bit addresses, little-endian layout and alignment rules stay explicit: a guest
// pointer is a std::uint32_t address, never a host pointer. Misaligned or unmapped accesses throw
// runtime::GuestMemoryFault, as the original code would have raised an address or TLB exception.
#pragma once

#include "p3fes/ee/ee_state.hpp"
#include "p3fes/runtime/guest_memory.hpp"

#include <bit>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <type_traits>

namespace p3fes::hle {

// Runs guest code on `state` until it reaches `returnAddress` (not in a delay slot). Returns an
// empty string when it got there, otherwise why it could not (the state is then unspecified).
// The executor provides it; the shadow verifier gives a stricter one (no kernel calls).
using GuestRunner = std::function<std::string(ee::EEState& state, std::uint32_t returnAddress)>;

// A guest call made from native code could not complete (see GuestRunner).
class GuestCallFailed : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// The return address native code gives guest functions it calls. Nothing is ever executed there:
// the runner stops before it. It is below the kernel's own callback return address (0x1000), in
// the kernel area no game code jumps to.
inline constexpr std::uint32_t kNativeCallReturn = 0x00000F00u;

// Guest scalar types a native function may load and store.
template <typename T>
concept GuestScalar = std::is_same_v<T, std::uint8_t> || std::is_same_v<T, std::int8_t> ||
                      std::is_same_v<T, std::uint16_t> || std::is_same_v<T, std::int16_t> ||
                      std::is_same_v<T, std::uint32_t> || std::is_same_v<T, std::int32_t> ||
                      std::is_same_v<T, std::uint64_t> || std::is_same_v<T, std::int64_t> ||
                      std::is_same_v<T, float>;

class Guest {
public:
    Guest(ee::EEState& cpu, runtime::GuestMemory& memory, GuestRunner runner)
        : cpu_(cpu), memory_(memory), runner_(std::move(runner))
    {
    }

    [[nodiscard]] ee::EEState& cpu() noexcept { return cpu_; }
    [[nodiscard]] runtime::GuestMemory& memory() noexcept { return memory_; }

    template <GuestScalar T>
    [[nodiscard]] T load(std::uint32_t address)
    {
        if constexpr (sizeof(T) == 1) return static_cast<T>(memory_.load8(address));
        else if constexpr (sizeof(T) == 2) return static_cast<T>(memory_.load16(address));
        else if constexpr (std::is_same_v<T, float>) return std::bit_cast<float>(memory_.load32(address));
        else if constexpr (sizeof(T) == 4) return static_cast<T>(memory_.load32(address));
        else return static_cast<T>(memory_.load64(address));
    }

    template <GuestScalar T>
    void store(std::uint32_t address, T value)
    {
        if constexpr (sizeof(T) == 1) memory_.store8(address, static_cast<std::uint8_t>(value));
        else if constexpr (sizeof(T) == 2) memory_.store16(address, static_cast<std::uint16_t>(value));
        else if constexpr (std::is_same_v<T, float>) memory_.store32(address, std::bit_cast<std::uint32_t>(value));
        else if constexpr (sizeof(T) == 4) memory_.store32(address, static_cast<std::uint32_t>(value));
        else memory_.store64(address, static_cast<std::uint64_t>(value));
    }

    // Integer arguments of the native function being run, as the caller passed them in
    // $a0-$a3, $t0-$t3. The value is the low bits of the register, as the callee's own code
    // would read them.
    template <typename T>
    [[nodiscard]] T arg(unsigned index) const
    {
        static_assert(std::is_integral_v<T> && sizeof(T) <= 8);
        const unsigned reg = index < 4 ? 4 + index : 8 + (index - 4);
        return static_cast<T>(cpu_.r(reg).u64(0));
    }

    // Return value in $v0. Integers are sign-extended from 32 bits (MIPS keeps 32-bit values
    // sign-extended in 64-bit registers, also for unsigned types); 64-bit values are stored whole.
    template <typename T>
    void ret(T value)
    {
        static_assert(std::is_integral_v<T> || std::is_same_v<T, bool>);
        if constexpr (sizeof(T) == 8) {
            cpu_.r(2).setU64(0, static_cast<std::uint64_t>(value));
        } else {
            cpu_.r(2).setSext32(static_cast<std::uint32_t>(value));
        }
    }

    // Calls the guest function at `function` with integer arguments (at most 8, sign-extended
    // from 32 bits into $a0-$a3, $t0-$t3) and returns its $v0. The guest code runs on this
    // state: it sees the current $sp and returns to kNativeCallReturn; $pc and $ra are restored
    // afterwards. Throws GuestCallFailed if the runner cannot finish the call.
    std::uint64_t call(std::uint32_t function, std::initializer_list<std::int64_t> args = {});

private:
    ee::EEState& cpu_;
    runtime::GuestMemory& memory_;
    GuestRunner runner_;
};

// A typed guest variable at a fixed address: reads and writes go to guest memory each time.
template <GuestScalar T>
class Ref {
public:
    Ref(Guest& guest, std::uint32_t address) : guest_(&guest), address_(address) {}

    [[nodiscard]] std::uint32_t address() const noexcept { return address_; }
    [[nodiscard]] T get() const { return guest_->load<T>(address_); }
    operator T() const { return get(); } // NOLINT(google-explicit-constructor): reads like the C it replaces

    Ref& operator=(T value)
    {
        guest_->store<T>(address_, value);
        return *this;
    }
    Ref& operator|=(T value) { return *this = static_cast<T>(get() | value); }
    Ref& operator&=(T value) { return *this = static_cast<T>(get() & value); }

private:
    Guest* guest_;
    std::uint32_t address_;
};

// A guest array of T at a fixed address. Indexing is not bounds-checked, as in the original C:
// an out-of-range index addresses the neighbouring guest memory.
template <GuestScalar T>
class Array {
public:
    Array(Guest& guest, std::uint32_t base) : guest_(&guest), base_(base) {}

    [[nodiscard]] Ref<T> operator[](std::int32_t index) const
    {
        return {*guest_, base_ + static_cast<std::uint32_t>(index) * static_cast<std::uint32_t>(sizeof(T))};
    }
    [[nodiscard]] std::uint32_t address() const noexcept { return base_; }

private:
    Guest* guest_;
    std::uint32_t base_;
};

} // namespace p3fes::hle
