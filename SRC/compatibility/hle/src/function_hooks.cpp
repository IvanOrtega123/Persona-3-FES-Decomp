#include "p3fes/hle/function_hooks.hpp"

#include <stdexcept>

namespace p3fes::hle {

namespace {
constexpr unsigned kV0 = 2, kA0 = 4, kT0 = 8, kRa = 31;
}

void FunctionHooks::add(std::uint32_t address, std::string name, HookHandler handler)
{
    if ((address & 3u) != 0) throw std::invalid_argument("hook address not word aligned: " + name);
    if (!handler) throw std::invalid_argument("hook without handler: " + name);
    Hook h;
    h.address = address;
    h.name = std::move(name);
    h.handler = std::move(handler);
    if (!hooks_.emplace(address, std::move(h)).second) throw std::invalid_argument("address hooked twice");
}

Hook* FunctionHooks::find(std::uint32_t pc) noexcept
{
    const auto it = hooks_.find(pc);
    return it == hooks_.end() ? nullptr : &it->second;
}

Hook* FunctionHooks::run(ee::EEState& state, runtime::GuestMemory& memory, HookOutcome& outcome)
{
    if (state.inDelaySlot != 0) return nullptr;
    Hook* h = find(state.pc);
    if (h == nullptr) return nullptr;
    ++h->calls;
    outcome = h->handler(state, memory);
    if (outcome.action == HookOutcome::Action::Return) {
        const std::uint32_t ra = state.r(kRa).u32(0);
        state.pc = ra;
        state.nextPc = ra + 4;
        ++state.retired;
    }
    return h;
}

std::uint32_t argument(const ee::EEState& s, unsigned index) noexcept
{
    return s.r(index < 4 ? kA0 + index : kT0 + (index - 4)).u32(0);
}

void setResult(ee::EEState& s, std::uint32_t value) noexcept
{
    s.r(kV0).setU64(0, static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(value))));
}

} // namespace p3fes::hle
