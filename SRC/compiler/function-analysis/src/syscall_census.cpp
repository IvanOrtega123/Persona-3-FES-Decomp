#include "p3fes/analysis/syscall_census.hpp"

#include "p3fes/mips/r5900.hpp"

#include <algorithm>

namespace p3fes::analysis {
namespace {

constexpr std::uint8_t kV1 = 3;

std::uint32_t wordAt(std::span<const std::uint8_t> image, std::size_t offset)
{
    return static_cast<std::uint32_t>(image[offset]) | static_cast<std::uint32_t>(image[offset + 1]) << 8 |
           static_cast<std::uint32_t>(image[offset + 2]) << 16 | static_cast<std::uint32_t>(image[offset + 3]) << 24;
}

// Destination GPR of an instruction, if it writes one. Conservative: layouts whose destination is
// rd or rt are recognised; anything else that might write a GPR (COP transfers to rt) is included.
std::optional<std::uint8_t> gprDestination(const mips::Instruction& insn)
{
    using mips::Layout;
    if (insn.has(mips::kStore) || insn.has(mips::kBranch)) return std::nullopt;
    switch (mips::info(insn.op).layout) {
    case Layout::RdRsRt:
    case Layout::RdRtRs:
    case Layout::RdRtSa:
    case Layout::RdRs:
    case Layout::RdRt:
    case Layout::Rd:
    case Layout::JalrRdRs:
    case Layout::PmfhlRd:
        return insn.rd;
    case Layout::RtRsImmS:
    case Layout::RtRsImmU:
    case Layout::RtImmU:
    case Layout::Mem:
    case Layout::Cop0RtRd:
    case Layout::FpuRtFs:
    case Layout::FpuRtCs:
    case Layout::Cop2RtVf:
    case Layout::Cop2RtVi:
        return insn.rt;
    default:
        return std::nullopt;
    }
}

bool endsStraightLine(const mips::Instruction& insn)
{
    return insn.has(mips::kBranch) || insn.has(mips::kJump) || insn.has(mips::kIndirect) ||
           insn.has(mips::kExceptionReturn) || insn.has(mips::kException);
}

} // namespace

std::vector<SyscallSite> findSyscallSites(std::span<const std::uint8_t> image, std::uint32_t base,
                                          const SyscallCensusOptions& options)
{
    const std::uint64_t imageEnd = static_cast<std::uint64_t>(base) + (image.size() & ~std::size_t{3});
    const std::uint64_t begin = std::max<std::uint64_t>(options.codeBegin, base) + 3 & ~std::uint64_t{3};
    const std::uint64_t end = options.codeEnd == 0 ? imageEnd : std::min<std::uint64_t>(options.codeEnd, imageEnd);

    std::vector<SyscallSite> sites;
    for (std::uint64_t a = begin; a + 4 <= end; a += 4) {
        const auto addr = static_cast<std::uint32_t>(a);
        const auto insn = mips::decode(wordAt(image, addr - base), addr);
        if (insn.op != mips::Op::Syscall) continue;

        SyscallSite site;
        site.address = addr;
        for (unsigned back = 1; back <= options.maxLookback; ++back) {
            const std::uint64_t pa = a - 4ull * back;
            if (pa < begin) break;
            const auto prev = mips::decode(wordAt(image, static_cast<std::size_t>(pa - base)), static_cast<std::uint32_t>(pa));
            if (!prev.valid() || endsStraightLine(prev)) break;
            // The word before `prev` may be a branch whose delay slot `prev` is: then `prev` only
            // runs on that path, and what precedes it is a different path. Stop after `prev`.
            bool prevIsDelaySlot = false;
            if (pa >= begin + 4) {
                const auto pp = mips::decode(wordAt(image, static_cast<std::size_t>(pa - 4 - base)), static_cast<std::uint32_t>(pa - 4));
                prevIsDelaySlot = pp.has(mips::kDelaySlot);
            }
            if (const auto dest = gprDestination(prev); dest && *dest == kV1) {
                const bool fromZero = prev.rs == 0;
                switch (prev.op) {
                case mips::Op::Addiu:
                case mips::Op::Daddiu:
                case mips::Op::Addi:
                    if (fromZero) site.number = prev.simm;
                    break;
                case mips::Op::Ori:
                    if (fromZero) site.number = static_cast<std::int32_t>(prev.uimm);
                    break;
                default:
                    break;
                }
                if (site.number) site.numberSetAt = static_cast<std::uint32_t>(pa);
                break;
            }
            if (prevIsDelaySlot) break;
        }
        sites.push_back(site);
    }
    return sites;
}

} // namespace p3fes::analysis
