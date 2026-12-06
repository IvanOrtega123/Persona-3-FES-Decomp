// Conservative function discovery over a loaded R5900 executable image.
//
// Function starts come from evidence, strongest first:
//   entry          the ELF entry point
//   call           target of a jal / bal reached by control flow from an accepted function
//   tail_jump      target of a `j` that leaves its function: before its start, or at/after the
//                  next known function start (a tail call)
//   jump_table     not a start: jump-table targets stay inside their function
//   address_const  a lui/addiu (or lui/ori) constant built in accepted code, landing on a function
//                  boundary (right after another function's last instruction)
//   data_pointer   a 32-bit word anywhere in the image equal to such a boundary address
//   gap            the first instruction after an accepted function, when the uncovered words
//                  that follow decode cleanly and return (nobody was seen calling it)
// Every address_const/data_pointer/gap start must pass the same check: control flow from it
// decodes without undefined or non-canonical words, stays out of other functions' bodies, and
// either leaves through a `jr $ra`, tail jumps to known starts or a `jr reg` that is not a switch
// (a tail call through a function pointer), or, with no exit at all (a never-returning loop),
// covers every word up to the next known function.
//
// Nothing here knows about Persona 3: it works on any R5900 image (AGENTS.md section 4).
#pragma once

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace p3fes::analysis {

enum class StartEvidence : std::uint8_t { Entry, Call, TailJump, AddressConstant, DataPointer, Gap };
std::string_view toString(StartEvidence e) noexcept;

struct JumpTable {
    std::uint32_t jumpAddress = 0;  // the jr
    std::uint32_t tableAddress = 0;
    std::uint32_t entries = 0;
};

struct DiscoveredFunction {
    std::uint32_t start = 0;
    std::uint32_t end = 0;           // one past the last reached instruction (delay slots included)
    StartEvidence evidence = StartEvidence::Call;
    std::uint32_t callSites = 0;     // jal/bal sites seen targeting this start
    bool returns = false;            // reaches jr $ra
    bool clean = true;               // no undefined or non-canonical word reached
    bool contiguous = true;          // every word in [start, end) was reached
    std::uint32_t unresolvedIndirectJumps = 0; // jr rN (N != ra) that is not a recognized table
};

struct DiscoveryOptions {
    std::uint32_t entry = 0;
    bool useAddressConstants = true;
    bool useDataPointers = true;
    bool useGaps = true;
    std::uint32_t maxTableEntries = 1024;
};

struct Discovery {
    std::vector<DiscoveredFunction> functions; // sorted by start, no two with the same start
    std::vector<JumpTable> jumpTables;
    std::uint32_t codeEnd = 0;  // end of the highest call-reached function: the code region's limit
};

// `image` holds the bytes loaded at `base` (little-endian words). Throws std::invalid_argument
// if the entry point is outside the image or misaligned.
Discovery discoverFunctions(std::span<const std::uint8_t> image, std::uint32_t base, const DiscoveryOptions& options);

} // namespace p3fes::analysis
