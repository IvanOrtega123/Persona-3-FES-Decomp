#include "p3fes/hle/guest.hpp"

namespace p3fes::hle {

std::uint64_t Guest::call(std::uint32_t function, std::initializer_list<std::int64_t> args)
{
    if (args.size() > 8) throw std::invalid_argument("guest call with more than 8 integer arguments");
    if (!runner_) throw GuestCallFailed("no guest runner: native code cannot call guest functions here");
    unsigned i = 0;
    for (const auto a : args) {
        const unsigned reg = i < 4 ? 4 + i : 8 + (i - 4);
        cpu_.r(reg).setSext32(static_cast<std::uint32_t>(a));
        ++i;
    }
    const std::uint32_t savedPc = cpu_.pc;
    const std::uint32_t savedNextPc = cpu_.nextPc;
    const std::uint32_t savedDelay = cpu_.inDelaySlot;
    const ee::GuestGpr savedRa = cpu_.r(31);

    cpu_.r(31).setU64(0, kNativeCallReturn);
    cpu_.pc = function;
    cpu_.nextPc = function + 4;
    cpu_.inDelaySlot = 0;
    const std::string failure = runner_(cpu_, kNativeCallReturn);
    if (!failure.empty()) throw GuestCallFailed(failure);

    cpu_.pc = savedPc;
    cpu_.nextPc = savedNextPc;
    cpu_.inDelaySlot = savedDelay;
    cpu_.r(31) = savedRa;
    return cpu_.r(2).u64(0);
}

} // namespace p3fes::hle
