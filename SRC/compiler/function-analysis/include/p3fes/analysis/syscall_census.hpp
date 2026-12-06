// Static census of `syscall` instructions in an R5900 image.
//
// On the PS2 the EE kernel call number is passed in $v1 (EE kernel convention used by the Sony
// libkernel wrappers and documented by ps2sdk's syscallnr.h). For every `syscall` word inside the
// given code range this finds the value of $v1 at that point when it is set by a constant in the
// same straight-line run of code before it:
//
//   addiu/daddiu/addi/ori v1, zero, imm   -> resolved (sign-extended for the add forms)
//
// The backward scan stops (unresolved) at a branch/jump, a delay slot boundary, any other write to
// $v1, or after `maxLookback` instructions. Nothing here knows the meaning of the numbers; that
// table lives in compatibility/kernel.
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace p3fes::analysis {

struct SyscallSite {
    std::uint32_t address = 0;               // the syscall instruction
    std::optional<std::int32_t> number;      // $v1 value, when resolved
    std::uint32_t numberSetAt = 0;           // address of the instruction that set $v1 (resolved only)
};

struct SyscallCensusOptions {
    std::uint32_t codeBegin = 0;  // inclusive
    std::uint32_t codeEnd = 0;    // exclusive; 0 = end of image
    unsigned maxLookback = 8;
};

std::vector<SyscallSite> findSyscallSites(std::span<const std::uint8_t> image, std::uint32_t base,
                                          const SyscallCensusOptions& options);

} // namespace p3fes::analysis
